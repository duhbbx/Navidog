#include "navidog/olap_workbench.hpp"
#include "navidog/tablespaces.hpp"
#include "navidog/manual_jdbc_profiles.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/namespace_design.hpp"
#include "navidog/sql.hpp"
#include "navidog/goldendb.hpp"
#include <algorithm>

#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QScopeGuard>
#include <QVersionNumber>

namespace navidog {
namespace {
using Family = TablespaceFamily;
using Action = TablespaceAction;
const QRegularExpression oceanBaseCommunity(R"(OceanBase[_ -]?CE\b|\bCommunity Edition\b)",
                                           QRegularExpression::CaseInsensitiveOption);
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString identifier(const QString& value, const ConnectionProfile& profile) {
    const auto family = tablespaceFamily(profile.driver);
    const int limit = family == Family::OceanBaseOracle ? 30
        : family == Family::Oracle || family == Family::Dameng || family == Family::Db2 ? 128
        : family == Family::MySql || family == Family::OceanBaseMySql || family == Family::YashanDb ? 64 : 63;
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
    if (family == Family::PostgreSql || family==Family::Yugabyte)
        value.replace("\\", "\\\\");
    value.replace("'", "''");
    return (family == Family::PostgreSql || family==Family::Yugabyte ? "E'" : "'") + value + "'";
}

QString mysqlTablespaceCreate(const QString& name, const QString& datafile) {
    return "CREATE TABLESPACE " + name + " ADD DATAFILE " + datafile + " ENGINE=InnoDB";
}

QString damengIndexPlacement(const QString& definition, const QString& target, const ConnectionProfile& profile) {
    const auto bytes = definition.trimmed().toUtf8();
    const std::string_view source(bytes.constData(), bytes.size());
    std::string error;
    if (!sql::isSingleStatement(source, sql::Dialect::Oracle, error))
        fail("达梦索引定义必须是单条完整的 CREATE INDEX 语句。");
    const auto lexed = sql::lex(source, sql::Dialect::Oracle);
    QVector<sql::Token> tokens;
    for (const auto& token : lexed.tokens)
        if (token.kind != sql::TokenKind::Comment) tokens << token;
    const auto value = [&](qsizetype index) {
        const auto& token = tokens.at(index);
        return QString::fromUtf8(bytes.mid(token.begin, token.end - token.begin));
    };
    const auto keyword = [&](qsizetype index, const char* word) {
        return index < tokens.size() && tokens.at(index).kind == sql::TokenKind::Word &&
            value(index).compare(QLatin1String(word), Qt::CaseInsensitive) == 0;
    };
    if (!keyword(0,"CREATE") || !(keyword(1,"INDEX") || (keyword(1,"UNIQUE") && keyword(2,"INDEX"))))
        fail("仅支持可通过 CREATE OR REPLACE 原位重建的达梦二级索引。");
    qsizetype begin = -1, end = -1;
    int depth = 0;
    for (qsizetype index = 2; index < tokens.size(); ++index) {
        const auto token = value(index);
        if (depth == 0 && (keyword(index,"ONLINE") || keyword(index,"UNUSABLE") || keyword(index,"NOSORT")))
            fail("此索引选项与达梦 CREATE OR REPLACE 不兼容。");
        if (depth == 0 && keyword(index,"STORAGE")) {
            if (index + 3 >= tokens.size() || value(index+1) != "(" || !keyword(index+2,"ON") || begin >= 0)
                fail("无法确认达梦索引的存储位置。");
            const auto& space = tokens[index+3];
            if (space.kind != sql::TokenKind::Identifier && space.kind != sql::TokenKind::Word)
                fail("无法确认达梦索引的表空间。");
            begin = space.begin;
            end = space.end;
        }
        if (token == "(") ++depth;
        else if (token == ")") --depth;
    }
    if (begin < 0 || depth != 0) fail("索引定义缺少可识别的存储子句。");
    auto replacement = bytes;
    replacement.replace(begin, end - begin, identifier(target, profile).toUtf8());
    replacement.insert(tokens.front().end, " OR REPLACE");
    if (replacement.endsWith(';')) replacement.chop(1);
    return QString::fromUtf8(replacement);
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
    if (family == Family::PostgreSql || family==Family::Yugabyte)
        return name.startsWith("pg_");
    if (family == Family::Oracle)
        return oracleSystemSpace(name) || node.detail == "UNDO";
    if (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql)
        return oracleSystemSpace(name) || name == "temp" || name.startsWith("undo");
    if (family==Family::GBase8a) return name=="sys_tablespace";
    if (family == Family::MySql)
        return name == "mysql" || name.startsWith("innodb_");
    if (family == Family::Dameng)
        return QStringList{"system", "rlog", "roll", "temp", "main", "hmain"}.contains(name);
    if (family == Family::YashanDb)
        return QStringList{"system", "sysaux", "users", "users_aim", "temp", "undo", "swap", "cache"}.contains(name) ||
            node.detail == "UNDO" || node.detail == "SWAP";
    if (family == Family::MariaDb || family == Family::GoldenDb) return false;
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

QString replicaPlacementJson(const QString& value,bool readReplica) {
    if (value.trimmed().isEmpty()) return {};
    if (value.toUtf8().size()>65536) fail("副本配置超过 64 KiB。");
    QJsonParseError error;
    const auto parsed=QJsonDocument::fromJson(value.toUtf8(),&error);
    if (error.error!=QJsonParseError::NoError || !parsed.isObject())
        fail("请输入副本配置 JSON 对象。");
    const auto json=parsed.object();
    const auto total=json.value("num_replicas").toInt();
    const auto blocks=json.value("placement_blocks");
    if (total<1 || !blocks.isArray() || blocks.toArray().isEmpty())
        fail("请设置正整数 num_replicas 和 placement_blocks。");
    QSet<QString> locations;
    QSet<int> leaders;
    qint64 minimum=0;
    for (const auto& entry:blocks.toArray()) {
        const auto block=entry.toObject();
        const auto cloud=block.value("cloud").toString(),region=block.value("region").toString(),
            zone=block.value("zone").toString();
        const auto replicas=block.value("min_num_replicas").toInt();
        if (cloud.isEmpty() || region.isEmpty() || zone.isEmpty() || (region=="*" && zone!="*") || replicas<1)
            fail("每个区域块需要云、区域、可用区和正整数副本下限。");
        const auto location=cloud+QChar(0)+region+QChar(0)+zone;
        if (locations.contains(location)) fail("副本配置中有重复的区域块。");
        locations.insert(location);
        minimum+=replicas;
        if (block.contains("leader_preference")) {
            const auto priority=block.value("leader_preference").toInt();
            if (readReplica || priority<1) fail("仅主副本支持正整数的 leader_preference。");
            leaders.insert(priority);
        }
    }
    if (minimum>total) fail("各区域副本下限之和不能超过总数。");
    for (int priority=1;priority<=leaders.size();++priority)
        if (!leaders.contains(priority)) fail("Leader 优先级应从 1 连续编号。");
    return QString::fromUtf8(parsed.toJson(QJsonDocument::Compact));
}

struct SpaceRows {
    QVector<CatalogNode> nodes;
    bool truncated = false;
};

SpaceRows spaces(Database& db, const ConnectionProfile& profile, const Cancellation& cancel,
                 const QString& name = {}, bool encryptionId = false) {
    const auto family = tablespaceFamily(profile.driver);
    const bool one = !name.isEmpty();
    const int limit = one ? 2 : 1000;
    const QVector<QVariant> args = one ? QVector<QVariant>{name} : QVector<QVariant>{};
    QueryResult result;
    SpaceRows spaces;
    if (family==Family::GBase8a) {
        const auto active=read(db,"SELECT DATABASE()",cancel,{},2).rows.value(0).value(0).toString();
        if (active.isEmpty() || (!profile.database.isEmpty() && active!=profile.database))
            fail("请在相同的 GBase 8a 数据库会话读取表空间。");
        result=read(db,"SHOW FULL TABLESPACES",cancel,{},1000);
        for (const auto& row:result.rows) {
            const auto object=row.value(0).toString();
            if (object.isEmpty() || (one && object!=name)) continue;
            const auto path=row.value(1).toString();
            auto node=item(object,active+"."+object+"@"+path,"EXPRESS",
                {{"location",path},{"default",row.value(2).toString().compare("yes",Qt::CaseInsensitive)==0}});
            node.database=active;
            spaces.nodes<<node;
        }
        spaces.truncated=result.truncated || result.cellTruncated;
        return spaces;
    }
    if (family==Family::Yugabyte) {
        result=read(db,QString("SELECT s.spcname,s.oid::text,pg_get_userbyid(s.spcowner),"
            "(SELECT option_value FROM pg_catalog.pg_options_to_table(s.spcoptions) WHERE option_name='replica_placement'),"
            "(SELECT option_value FROM pg_catalog.pg_options_to_table(s.spcoptions) WHERE option_name='read_replica_placement'),"
            "shobj_description(s.oid,'pg_tablespace') FROM pg_catalog.pg_tablespace s")+
            (one ? " WHERE s.spcname=$1" : "")+" ORDER BY s.spcname",cancel,args,limit);
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            auto node=item(name,row.value(1).toString(),"副本放置",{
                {"owner",row.value(2)},{"replicaPlacement",row.value(3)},{"readReplicaPlacement",row.value(4)},
                {"system",name.startsWith("pg_")}});
            node.comment=row.value(5).toString();
            spaces.nodes << node;
        }
    } else if (family == Family::PostgreSql) {
        const bool hasQuota = hasGaussDatabaseNode(profile.driver) || usesGaussWireCatalog(profile.driver);
        const bool kingbase = profile.driver==DatabaseKind::Kingbase;
        const bool uxdb=profile.driver==DatabaseKind::UxDb;
        const PostgresCatalogNames names(profile.driver);
        const auto nameFilter = usesPostgresJdbcBindings(profile.driver) ? " WHERE spcname=?" : " WHERE spcname=$1";
        const auto catalogName = names.object("tablespace");
        QString quotaSchema;
        QMap<QString,QString> quotas;
        if (kingbase) {
            const auto plugin=db.execute("SELECT n.nspname FROM sys_catalog.sys_extension e "
                "JOIN sys_catalog.sys_namespace n ON n.oid=e.extnamespace WHERE e.extname='sys_spacequota'",
                {2,8192,2048},cancel);
            if (plugin.error.isEmpty() && !plugin.cancelled && !plugin.truncated && plugin.rows.size()==1) {
                const auto schema=plugin.rows.front().value(0).toString();
                if (!schema.isEmpty()) {
                    const auto existing=db.execute("SELECT spcname,quota::text FROM " + identifier(schema,profile) +
                        ".sys_space_quota",{1000,2097152,2048},cancel);
                    if (existing.error.isEmpty() && !existing.cancelled && !existing.truncated && !existing.cellTruncated) {
                        quotaSchema=schema;
                        for (const auto& quota:existing.rows) quotas.insert(quota.value(0).toString(),quota.value(1).toString());
                    }
                }
            }
        }
        const auto ownerFunction=uxdb ? names.object("get_userbyid") : names.prefix+"get_userbyid";
        const auto locationFunction=uxdb ? names.object("tablespace_location") : names.prefix+"tablespace_location";
        result = read(db, "SELECT spcname,oid::text,"+ownerFunction+"(spcowner),"+
            locationFunction+"(oid),spcoptions::text,shobj_description(oid,"+names.relationNameSql("tablespace")+")" +
            (hasQuota ? ",spcmaxsize" : uxdb ? ",(SELECT lower(option_value) FROM ux_catalog.ux_options_to_table(spcoptions) "
                 "WHERE lower(option_name)='max_space_size')" : "") + " FROM "+catalogName + (one ? nameFilter : "") + " ORDER BY spcname",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto name = row[0].toString();
            auto node = item(name, row[1].toString(), {}, {
                {"owner", row[2]}, {"location", row[3]}, {"options", row[4]},
                {"system", name.startsWith(names.prefix,Qt::CaseInsensitive) ||
                    (profile.driver==DatabaseKind::Cloudberry && name.startsWith("gp_",Qt::CaseInsensitive))}
            });
            node.comment = row[5].toString();
            if (kingbase) {
                const auto options = row.value(4).toString();
                static const QRegularExpression offline(R"((?:^|[,{])online_mode=(?:false|off|0)(?=[,}]|$))",QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression readOnly(R"((?:^|[,{])readonly_mode=(?:true|on|1)(?=[,}]|$))",QRegularExpression::CaseInsensitiveOption);
                node.tableProperties["status"] = offline.match(options).hasMatch() ? "OFFLINE" : "ONLINE";
                node.tableProperties["readOnly"] = readOnly.match(options).hasMatch();
                if (!quotaSchema.isEmpty()) {
                    const auto quota=quotas.value(name);
                    node.tableProperties["quotaSchema"]=quotaSchema;
                    node.tableProperties["quotaBytes"]=quota;
                    node.tableProperties["maxSize"]=quota.isEmpty() ? QString("UNLIMITED") : quota+" B";
                }
            }
            if (uxdb) {
                const auto option = row.value(6).toString().trimmed().toUpper();
                node.tableProperties["maxSize"] = option.isEmpty() ? QString("UNLIMITED") : option;
            }
            if (hasQuota) {
                auto limit = row.value(6).toString().trimmed();
                bool isBytes = false;
                const auto bytes = limit.toULongLong(&isBytes);
                if (isBytes && bytes && bytes % 1024 == 0)
                    limit = QString::number(bytes / 1024) + "KB";
                node.tableProperties["maxSize"] = limit.isEmpty() || limit == "0" ? QString("UNLIMITED") : limit;
            }
            spaces.nodes << node;
        }
    } else if (family == Family::Oracle) {
        const auto select = [&](const QString& view) {
            return read(db, "SELECT tablespace_name,contents,status,logging,bigfile,block_size,"
                            "extent_management,segment_space_management,force_logging FROM " + view +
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
                {"forceLogging", row.value(8)},
                {"system", oracleSystemSpace(name) || type == "UNDO"}
            });
        }
    } else if (family == Family::GoldenDb) {
        const auto pick = [&](const QString& view) {
            return goldenDbCatalogAvailable(db,
                "SELECT tablespace_name,contents,status FROM " + view + " WHERE 1=0",cancel);
        };
        const QString view = pick("dba_tablespaces") ? "dba_tablespaces" :
                             pick("user_tablespaces") ? "user_tablespaces" : "";
        const auto filter = QString(one ? " AND tablespace_name=?" : "");
        if (view.isEmpty()) {
            result = read(db, "SELECT DISTINCT tablespace_name FROM information_schema.FILES "
                          "WHERE tablespace_name IS NOT NULL" + filter + " ORDER BY tablespace_name",
                          cancel,args,limit);
        } else {
            result = read(db, "SELECT tablespace_name,contents,status FROM " + view +
                          " WHERE tablespace_name IS NOT NULL" + filter + " ORDER BY tablespace_name",
                          cancel,args,limit);
        }
        for (const auto& row : result.rows)
            spaces.nodes << item(row.value(0).toString(),{},row.value(1).toString(),
                                 {{"status",row.value(2)},{"catalog",view}});
    } else if (family == Family::YashanDb) {
        const auto select = [&](const QString& view) {
            return read(db, "SELECT tablespace_name,id,contents,status,block_size,total_bytes,user_bytes,"
                "max_size,allocation_type,logging,encrypted,compressed FROM SYS." + view +
                (one ? " WHERE tablespace_name=?" : "") + " ORDER BY tablespace_name", cancel, args, limit);
        };
        try {
            result = select("DBA_TABLESPACES");
        } catch (const std::exception& error) {
            const auto message = QString::fromUtf8(error.what());
            if (cancel->load() || (!message.contains("YAS-02012") && !message.contains("YAS-01031"))) throw;
            result = select("USER_TABLESPACES");
        }
        for (const auto& row : result.rows)
            spaces.nodes << item(row[0].toString(), row[1].toString(), row[2].toString(), {
                {"status",row[3]}, {"blockSize",row[4]}, {"bytes",row[5]}, {"freeBytes",row[6]},
                {"maxBytes",row[7]}, {"extents",row[8]}, {"logging",row[9]},
                {"encryption",row[10]}, {"compression",row[11]}
            });
    } else if (family == Family::OceanBaseOracle) {
        const auto select = [&](const QString& view) {
            return read(db, "SELECT tablespace_name,encrypted,def_tab_compression FROM SYS." + view +
                (one ? " WHERE tablespace_name=?" : "") + " ORDER BY tablespace_name", cancel, args, limit);
        };
        try {
            result = select("DBA_TABLESPACES");
        } catch (const std::exception& error) {
            const auto message = QString::fromUtf8(error.what());
            if (cancel->load() || (!message.contains("00942") && !message.contains("01031"))) throw;
            result = select("USER_TABLESPACES");
        }
        const auto alterEncryption = QVersionNumber::fromString(db.serverVersion()) >= QVersionNumber(5, 0, 1);
        for (const auto& row : result.rows) {
            const auto name = row.value(0).toString();
            spaces.nodes << item(name, {}, "租户逻辑表空间", {
                {"encryption", row.value(1)}, {"compression", row.value(2)}, {"canEncrypt", alterEncryption}
            });
        }
    } else if (family == Family::OceanBaseMySql) {
        if (!encryptionId) {
            try {
                result = read(db,
                    "SELECT s.TABLESPACE_NAME,s.TABLESPACE_ID FROM oceanbase.__ALL_VIRTUAL_TENANT_TABLESPACE s "
                    "JOIN oceanbase.DBA_OB_TENANTS t ON t.TENANT_ID=s.TENANT_ID "
                    "WHERE t.TENANT_TYPE='USER' AND t.COMPATIBILITY_MODE='MYSQL'" +
                    QString(one ? " AND BINARY s.TABLESPACE_NAME=?" : "") +
                    " ORDER BY s.TABLESPACE_NAME",cancel,args,limit);
                for (const auto& row : result.rows) {
                    const auto name = row.value(0).toString();
                    const auto id = row.value(1).toString();
                    if (name.isEmpty() || id.isEmpty()) continue;
                    spaces.nodes << item(name,id,"租户逻辑表空间",{});
                }
                spaces.truncated = result.truncated || result.cellTruncated;
                return spaces;
            } catch (const std::exception&) {
                if (cancel->load() || one) throw;
            }
        }
        // Some tenant accounts can only see the encryption view, in which
        // names are unavailable. Keep ID-only entries read-only.
        result = read(db, "SELECT TABLESPACE_ID, ENCRYPTIONALG, ENCRYPTED, STATUS "
            "FROM oceanbase.V$ENCRYPTED_TABLESPACES" + QString(one ? " WHERE TABLESPACE_ID=?" : "") +
            " ORDER BY TABLESPACE_ID",cancel,args,limit);
        for (const auto& row : result.rows) {
            const auto id = row.value(0).toString();
            if (id.isEmpty()) continue;
            auto space = item(id,id,"加密逻辑表空间",{{"encryption",row.value(1)},{"encrypted",row.value(2)},
                                                         {"status",row.value(3)},{"encryptionId",true}});
            space.name = "表空间 #" + id;
            spaces.nodes << std::move(space);
        }
    } else if (family == Family::MySql) {
        const auto version = mysqlVersion(db.serverVersion());
        const bool modern = version >= QVersionNumber(8, 0);
        const bool polar = profile.driver == DatabaseKind::PolarDbMySql;
        const bool standard = profile.driver == DatabaseKind::PolarDbXStandard;
        if (polar && version < QVersionNumber(5,7))
            fail("浏览通用 InnoDB 表空间需要 PolarDB MySQL 5.7 或更高版本。");
        const bool encryption = polar || standard
            ? modern && !read(db,"SELECT 1 FROM information_schema.COLUMNS "
                "WHERE TABLE_SCHEMA='information_schema' AND TABLE_NAME='INNODB_TABLESPACES' "
                "AND COLUMN_NAME='ENCRYPTION'",cancel,{},1).rows.isEmpty()
            : version >= QVersionNumber(8, 0, 13);
        const bool growth = !polar && !standard && version >= QVersionNumber(8, 0, 23);
        const QString table = modern ? "INNODB_TABLESPACES" : "INNODB_SYS_TABLESPACES";
        const QString spaceTypes = standard ?
            " WHERE (SPACE_TYPE='General' OR (SPACE_TYPE='Single' AND LOCATE('/',NAME)>0 AND "
            "LOWER(SUBSTRING_INDEX(NAME,'/',1)) NOT IN ('mysql','sys','information_schema','performance_schema')))" :
            " WHERE SPACE_TYPE='General'";
        result = read(db, "SELECT NAME,SPACE,SPACE_TYPE,FILE_SIZE,ALLOCATED_SIZE" +
            (encryption ? QString(",ENCRYPTION") : QString(",NULL")) +
            (growth ? QString(",AUTOEXTEND_SIZE") : QString(",NULL")) + " FROM information_schema." + table +
            spaceTypes + (one ? " AND BINARY NAME=?1" : "") + " ORDER BY NAME",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            spaces.nodes << item(row[0].toString(), row[1].toString(), row[2].toString(), {
                {"bytes", row[3]}, {"allocated", row[4]}, {"encryption", row.value(5)},
                {"canRename", modern && !standard}, {"canEncrypt", encryption && !standard}, {"autoExtendBytes", row.value(6)},
                {"maxAutoExtendMiB", growth ? (version == QVersionNumber(8, 0, 23) ? 64 : 4096) : 0}
            });
        }
    } else if (family == Family::MariaDb) {
        const auto filename = read(db, "SELECT 1 FROM information_schema.COLUMNS "
            "WHERE TABLE_SCHEMA='information_schema' AND TABLE_NAME='INNODB_SYS_TABLESPACES' "
            "AND COLUMN_NAME='FILENAME'", cancel, {}, 1);
        const QString path = !filename.rows.isEmpty() ? "s.FILENAME" :
            "(SELECT MIN(f.PATH) FROM information_schema.INNODB_SYS_DATAFILES f WHERE f.SPACE=s.SPACE)";
        const QString decode =
            "CONVERT(CAST(CAST(SUBSTRING_INDEX(s.NAME,'/',%1) AS BINARY) AS CHAR CHARACTER SET filename) USING utf8mb4)";
        result = read(db, "SELECT s.NAME,s.SPACE,s.PAGE_SIZE,s.ROW_FORMAT,s.FILE_SIZE,s.ALLOCATED_SIZE," +
            path + ',' + decode.arg(1) + ',' + decode.arg(-1) +
            " FROM information_schema.INNODB_SYS_TABLESPACES s WHERE s.SPACE>0 AND LOCATE('/',s.NAME)>0" +
            (one ? " AND BINARY s.NAME=?" : "") + " ORDER BY s.NAME",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto rawName = row.value(0).toString();
            const auto database = row.value(7).toString();
            CatalogNode scope;
            scope.kind = "database";
            scope.database = database;
            if (database.isEmpty() || isSystemCatalogNode(profile.driver, scope)) continue;
            auto node = item(rawName, row.value(1).toString(), "InnoDB 独立表空间", {
                {"pageSize", row.value(2)}, {"rowFormat", row.value(3)}, {"bytes", row.value(4)},
                {"allocated", row.value(5)}, {"dataFile", row.value(6)}
            });
            const auto table = row.value(8).toString();
            if (!table.isEmpty() && !rawName.contains("#P#", Qt::CaseInsensitive))
                node.name = database + '.' + table;
            node.database = database;
            spaces.nodes << node;
        }
    } else if (family == Family::Dameng) {
        const auto filter = QString(" FROM SYS.V$TABLESPACE") + (one ? " WHERE NAME=?" : "") + " ORDER BY NAME";
        const auto fields = QString("SELECT DISTINCT NAME, ID, TYPE$, STATUS$, TOTAL_SIZE, FILE_NUM");
        try {
            result = read(db, fields + ", FILE_LIMIT" + filter, cancel, args, limit);
        } catch (const std::exception& error) {
            if (cancel->load() || !QString::fromUtf8(error.what()).contains("FILE_LIMIT", Qt::CaseInsensitive)) throw;
            result = read(db, fields + filter, cancel, args, limit);
        }
        for (const auto& row : result.rows) {
            const auto name = row[0].toString();
            const QString type = row[2].toInt() == 2 ? "TEMPORARY" : "PERMANENT";
            const auto status = row[3].toInt();
            const auto states = QStringList{"ONLINE", "OFFLINE", "RES_OFFLINE", "CORRUPT"};
            spaces.nodes << item(name, row[1].toString(), type, {
                {"status", states.value(status)}, {"pages", row[4]}, {"files", row[5]}, {"fileLimit",row.value(6)}
            });
        }
    } else if (family == Family::Db2) {
        result = read(db, QString("SELECT TBSPACE, TBSPACEID, CHAR(CREATE_TIME), OWNER, OWNERTYPE, "
            "TBSPACETYPE, DATATYPE, PAGESIZE, EXTENTSIZE, BUFFERPOOLID, PREFETCHSIZE FROM SYSCAT.TABLESPACES") +
            (one ? " WHERE TBSPACE=?" : "") + " ORDER BY TBSPACE", cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto type = row[6].toString();
            const QString label = type == "U" ? "用户临时" : type == "T" ? "系统临时"
                : type == "L" ? "大型" : "常规";
            spaces.nodes << item(row[0].toString(), row[1].toString() + "/" + row[2].toString(),
                label, {{"owner", row[3]}, {"system", row[4].toString() == "S" || type == "T"},
                        {"storage", row[5].toString() == "D" ? "数据库管理" : "系统管理"},
                        {"pageSize", row[7]}, {"extentSize", row[8]}, {"bufferPoolId", row[9]},
                        {"db2Prefetch",row.value(10)}});
        }
        try {
            const auto metrics = read(db, QString("SELECT TBSP_NAME,MEMBER,TBSP_TYPE,TBSP_USING_AUTO_STORAGE,"
                "TBSP_AUTO_RESIZE_ENABLED,TBSP_INCREASE_SIZE,TBSP_INCREASE_SIZE_PERCENT,TBSP_MAX_SIZE "
                "FROM TABLE(SYSPROC.MON_GET_TABLESPACE(CAST(? AS VARCHAR(128)),-2)) "
                "ORDER BY TBSP_NAME,MEMBER"), cancel, {one ? QVariant(name) : QVariant(QString(""))}, 8192);
            QHash<QString, QVariantList> bySpace;
            QSet<QString> automaticStorage;
            if (!metrics.truncated && !metrics.cellTruncated) {
                for (const auto& row : metrics.rows) {
                    const auto space = row.value(0).toString();
                    bySpace[space] << QVariant(QVariantList{row.value(1),row.value(2),row.value(3),row.value(4),
                        row.value(5),row.value(6),row.value(7)});
                    if (row.value(3).toInt() == 1) automaticStorage.insert(space);
                }
                QHash<QString, bool> allFiles;
                if (std::any_of(spaces.nodes.cbegin(), spaces.nodes.cend(), [&](const auto& space) {
                    return !reserved(space,family) && !automaticStorage.contains(space.object);
                })) {
                    try {
                        const auto files = read(db, QString("SELECT TBSP_NAME,MIN(CASE WHEN CONTAINER_TYPE='FILE' "
                            "THEN 1 ELSE 0 END) FROM TABLE(SYSPROC.MON_GET_CONTAINER(CAST(? AS VARCHAR(128)),-2)) "
                            "GROUP BY TBSP_NAME"), cancel, {one ? QVariant(name) : QVariant(QString(""))}, 4096);
                        if (!files.truncated && !files.cellTruncated)
                            for (const auto& row : files.rows)
                                allFiles.insert(row.value(0).toString(), row.value(1).toBool());
                    } catch (const std::exception&) {
                        if (cancel->load()) throw;
                    }
                }
                for (auto& space : spaces.nodes) {
                    if (space.detail != "常规" && space.detail != "大型") continue;
                    const auto members = bySpace.value(space.object);
                    if (members.isEmpty()) continue;
                    const auto eligible = [&](const QVariant& item) {
                        const auto member = item.toList();
                        return member.value(1).toString() == "DMS" &&
                            (member.value(2).toInt() == 1 || allFiles.value(space.object)) &&
                            !member.value(3).isNull();
                    };
                    if (std::all_of(members.cbegin(), members.cend(), eligible))
                        space.tableProperties["db2Growth"] = members;
                }
            }
        } catch (const std::exception&) {
            if (cancel->load()) throw;
            // The catalog is available even if this authorization lacks monitor access.
        }
    } else {
        fail("该数据库尚未接入独立表空间管理");
    }
    spaces.truncated = result.truncated || result.cellTruncated;
    return spaces;
}

QVariantMap yugabyteDatabaseStorage(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto data=read(db,
        "SELECT d.oid::text,COALESCE(NULLIF((SELECT substr(v.setting,length('default_tablespace=')+1) "
        "FROM pg_catalog.pg_db_role_setting s CROSS JOIN LATERAL unnest(s.setconfig) AS v(setting) "
        "WHERE s.setdatabase=d.oid AND s.setrole=0 AND split_part(v.setting,'=',1)='default_tablespace'),''),"
        "'pg_default') FROM pg_catalog.pg_database d WHERE d.datname=$1",cancel,{node.database},2);
    if (data.rows.size()!=1 || data.truncated || data.cellTruncated || !data.rows.front().value(0).toUInt())
        fail("无法确认 YSQL 数据库的默认表空间。");
    const auto& row=data.rows.front();
    return {{"databaseIdentity",row.value(0)},{"databaseDefault",row.value(1)}};
}

QVariantMap postgresDatabaseStorage(Database& db, const CatalogNode& node, const Cancellation& cancel,
                                    DatabaseKind kind = DatabaseKind::PostgreSQL) {
    const PostgresCatalogNames names(kind);
    const auto result = read(db, "SELECT d.oid::text,t.spcname FROM "+names.object("database")+" d "
        "JOIN "+names.object("tablespace")+" t ON t.oid=d.dattablespace WHERE d.datname=" +
        QString(usesPostgresJdbcBindings(kind) ? "?" : "$1") + " AND NOT d.datistemplate",
        cancel, {node.database}, 2);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1)
        fail("未能确认目标数据库的身份和表空间。");
    const auto& row = result.rows.front();
    return {{"databaseIdentity", row.value(0)}, {"databaseDefault", row.value(1)}};
}

QStringList postgresDatabaseStorageTargets(Database& db, const Cancellation& cancel, DatabaseKind kind) {
    const PostgresCatalogNames names(kind);
    const auto rows = read(db, "SELECT spcname FROM "+names.object("tablespace")+" WHERE LOWER(spcname)<>'"+names.prefix+"global' "
        "AND "+names.builtin("has_tablespace_privilege")+"(oid,'CREATE') ORDER BY spcname", cancel);
    if (rows.truncated || rows.cellTruncated) fail("未能完整读取目标表空间列表。");
    QStringList targets;
    for (const auto& row : rows.rows) targets << row.value(0).toString();
    return targets;
}

QPair<QString, QString> oracleDefaultTablespace(Database& db, bool temporary, const Cancellation& cancel) {
    const auto result = read(db, "SELECT property_value,SYS_CONTEXT('USERENV','CON_ID') FROM database_properties "
        "WHERE property_name=:1", cancel, {temporary ? "DEFAULT_TEMP_TABLESPACE" : "DEFAULT_PERMANENT_TABLESPACE"}, 2);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1 || result.rows.front().value(0).toString().isEmpty())
        fail("未能确认当前数据库的默认表空间。");
    return {result.rows.front().value(0).toString(), result.rows.front().value(1).toString()};
}

QueryResult storageFiles(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                         const Cancellation& cancel) {
    const auto family = tablespaceFamily(profile.driver);
    if (usesPostgresCatalogDdl(profile.driver) || usesPostgresJdbcBindings(profile.driver)) {
        const PostgresCatalogNames names(profile.driver);
        return read(db, "SELECT "+names.object("relation_filepath")+"(c.oid),"+names.object("relation_size")+"(c.oid),"+
            names.builtin("format")+"('%I.%I',n.nspname,c.relname),c.oid::text "
            "FROM "+names.object("class")+" c JOIN "+names.object("namespace")+" n ON n.oid=c.relnamespace "
            "JOIN "+names.object("database")+" d ON d.datname="+names.builtin("current_database")+"() "
            "WHERE COALESCE(NULLIF(c.reltablespace,0),d.dattablespace)=" +
            QString(usesPostgresJdbcBindings(profile.driver) ? "CAST(? AS oid) " : "$1::oid ") +
            "AND c.relkind IN ('r','i','m','S','t') AND c.relpersistence IN ('p','u') "
            "ORDER BY n.nspname,c.relname,c.oid", cancel, {node.key}, 250);
    }
    if (family == Family::Oracle) {
        const QString view = node.detail == "TEMPORARY" ? "dba_temp_files" : "dba_data_files";
        const auto blockSize = node.tableProperties["blockSize"].toInt();
        if (blockSize <= 0) fail("未能读取表空间的块大小");
        return read(db, "SELECT file_name,bytes,autoextensible,file_id,increment_by*" +
            QString::number(blockSize) + "/1024,maxbytes FROM " + view +
            " WHERE tablespace_name=:1 ORDER BY file_id", cancel, {node.object}, 250);
    }
    if (family == Family::YashanDb) {
        const bool temporary = node.detail == "TEMPORARY";
        const auto block = node.tableProperties.value("blockSize").toInt();
        if (block <= 0) fail("未能读取表空间的块大小");
        const auto columns = temporary ? "CASE autoextensible WHEN 'ON' THEN 'YES' ELSE 'NO' END,file_id,increment_by*" +
            QString::number(block) + "/1024,maxbytes,status FROM SYS.DBA_TEMP_FILES" :
            QString("autoextensible,file_id,next_size/1024,maxbytes,status FROM SYS.DBA_DATA_FILES");
        return read(db, "SELECT file_name,bytes," + columns + " WHERE tablespace_name=? ORDER BY file_id,file_name",
            cancel, {node.object}, 250);
    }
    if (family == Family::Dameng) {
        return read(db, "SELECT DISTINCT PATH, TOTAL_SIZE * PAGE_SIZE, "
            "CASE AUTO_EXTEND WHEN 1 THEN 'YES' ELSE 'NO' END, ID, NEXT_SIZE*1024, "
            "CAST(MAX_SIZE AS BIGINT)*1048576, CREATE_TIME FROM SYS.V$DATAFILE "
            "WHERE GROUP_ID=CAST(? AS INTEGER) ORDER BY PATH", cancel, {node.key}, 250);
    }
    if (family == Family::GoldenDb) {
        if (!node.tableProperties.value("catalog").toString().isEmpty()) {
            const QString view = node.detail == "TEMPORARY" ? "DBA_TEMP_FILES" : "DBA_DATA_FILES";
            return read(db,"SELECT file_name,bytes,autoextensible FROM " + view +
                        " WHERE tablespace_name=? ORDER BY file_name",cancel,{node.object},250);
        }
        return read(db,"SELECT DISTINCT FILE_NAME FROM information_schema.FILES "
                    "WHERE TABLESPACE_NAME=? AND FILE_NAME IS NOT NULL ORDER BY FILE_NAME",cancel,{node.object},250);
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
    const auto result = spaces(db, profile, cancel, baseline.object, baseline.tableProperties.value("encryptionId").toBool());
    if (result.truncated || result.nodes.size() != 1 || result.nodes[0].object != baseline.object ||
        (!baseline.key.isEmpty() && baseline.key != result.nodes[0].key))
        fail("表空间已变化，请刷新目录并核对所选对象");
    return result.nodes[0];
}
}

bool supportsOceanBaseMySqlDefaultTablespace(const QString& serverVersion) {
    const auto version = compilerDistributedMySqlVersion(DatabaseKind::OceanBase,DatabaseVersion::Auto,
                                                         DatabaseVersion::Unknown,serverVersion);
    return version && std::make_tuple(version->major,version->minor.value_or(0),version->patch.value_or(0)) >=
        std::make_tuple(5,0,1);
}

ConnectionProfile databaseTablespaceAdmin(ConnectionProfile profile, const CatalogNode& node) {
    if (profile.driver==DatabaseKind::GBase8a) {
        profile.database=node.database;
        profile.advanced.initialSql.clear();
        return profile;
    }
    if (profile.driver == DatabaseKind::MogDb) {
        auto url=mogDbJdbcAddress(profile);
        profile.database=node.database=="postgres" ? "template1" : "postgres";
        url.setPath('/'+profile.database,QUrl::DecodedMode);
        profile.jdbcConnectionUrl="jdbc:"+QString::fromUtf8(url.toEncoded());
    }
    if (profile.driver != DatabaseKind::OceanBase && profile.driver!=DatabaseKind::YugabyteDb &&
        (profile.database.isEmpty() || profile.database == node.database)) {
        const QString maintenance = profile.driver==DatabaseKind::Kingbase ? "test" :
            profile.driver==DatabaseKind::UxDb ? "uxdb" : profile.driver==DatabaseKind::HighGo ? "highgo" : "postgres";
        profile.database = node.database == maintenance ? QString("template1") : maintenance;
    }
    profile.advanced.initialSql.clear();
    return profile;
}

CatalogObjectDetails readDatabaseTablespaceSettings(Database& db, const ConnectionProfile& profile,
                                                    const CatalogNode& node, const Cancellation& cancel) {
    CatalogObjectDetails details;
    try {
        if (!supportsDatabaseTablespaceMove(profile.driver) || node.kind != "database" || node.database.isEmpty())
            fail("请选择支持设置默认表空间的数据库。");
        if (profile.driver==DatabaseKind::GBase8a) {
            const auto catalogue=spaces(db,profile,cancel);
            if (catalogue.truncated) fail("表空间目录未完整返回。");
            QStringList names;
            QString defaultName;
            for (const auto& space:catalogue.nodes) {
                names<<space.name;
                if (space.tableProperties.value("default").toBool()) defaultName=space.name;
            }
            if (defaultName.isEmpty()) fail("无法确认数据库的默认表空间。");
            details.settings={{"databaseDefault",defaultName},{"databaseIdentity",node.database},{"databaseTablespaces",names}};
        } else if (profile.driver == DatabaseKind::OceanBase) {
            if (!supportsOceanBaseMySqlDefaultTablespace(db.serverVersion()))
                fail("数据库默认表空间需要 OceanBase 5.0.1 或更高版本。");
            const auto result = read(db,"SHOW CREATE DATABASE " + quoteIdentifier(node.database,profile.driver),
                                     cancel,{},2);
            const auto ddl = result.rows.value(0).value(1).toString();
            if (result.rows.size()!=1 || result.truncated || result.cellTruncated || ddl.isEmpty())
                fail("无法读取当前数据库定义。");
            const auto bytes = ddl.toUtf8();
            const auto parsed = sql::lex(std::string_view(bytes.constData(),bytes.size()),sql::Dialect::MySQL);
            if (!parsed.diagnostics.empty()) fail("无法识别当前数据库定义。");
            const auto spelling = [&](const sql::Token& token) {
                return QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
            };
            QString name;
            for (size_t i = 0; i + 2 < parsed.tokens.size(); ++i) {
                const auto& first = parsed.tokens[i];
                const auto& second = parsed.tokens[i+1];
                const auto& value = parsed.tokens[i+2];
                if (first.kind != sql::TokenKind::Word || second.kind != sql::TokenKind::Word ||
                    spelling(first).compare("DEFAULT",Qt::CaseInsensitive)!=0 ||
                    spelling(second).compare("TABLESPACE",Qt::CaseInsensitive)!=0)
                    continue;
                const auto actual = spelling(value);
                if (value.kind == sql::TokenKind::Identifier)
                    name = actual.mid(1,actual.size()-2).replace("``","`");
                else if (value.kind == sql::TokenKind::Word && actual.compare("NULL",Qt::CaseInsensitive)!=0)
                    name = actual;
                break;
            }
            details.settings = {{"databaseDefault",name},{"databaseIdentity",ddl}};
        } else {
            details.settings = profile.driver==DatabaseKind::YugabyteDb ? yugabyteDatabaseStorage(db,node,cancel) :
                postgresDatabaseStorage(db,node,cancel,profile.driver);
            details.settings["databaseTablespaces"] = postgresDatabaseStorageTargets(db,cancel,profile.driver);
        }
    } catch (const std::exception& error) {
        details.cancelled = cancel->load();
        if (!details.cancelled) details.error = QString::fromUtf8(error.what());
    }
    return details;
}

TablespaceFamily tablespaceFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::IvorySql:
    case DatabaseKind::HighGo:
    case DatabaseKind::Vastbase:
    case DatabaseKind::GBase8c:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::Cloudberry:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::MogDb:
    case DatabaseKind::GaussDb:
    case DatabaseKind::Kingbase:
    case DatabaseKind::UxDb:
        return Family::PostgreSql;
    case DatabaseKind::YugabyteDb:
        return Family::Yugabyte;
    case DatabaseKind::Oracle:
        return Family::Oracle;
    case DatabaseKind::OceanBaseOracle:
        return Family::OceanBaseOracle;
    case DatabaseKind::OceanBase:
        return Family::OceanBaseMySql;
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
        return Family::MySql;
    case DatabaseKind::MariaDB:
        return Family::MariaDb;
    case DatabaseKind::Dameng:
        return Family::Dameng;
    case DatabaseKind::Db2:
        return Family::Db2;
    case DatabaseKind::YashanDb:
        return Family::YashanDb;
    case DatabaseKind::GoldenDb:
        return Family::GoldenDb;
    case DatabaseKind::GBase8a:
        return Family::GBase8a;
    default:
        return Family::Unsupported;
    }
}

bool oceanBaseTablespaceDdlLimited(const ConnectionProfile& profile, const CatalogNode& node) {
    return profile.driver == DatabaseKind::OceanBase &&
        (node.kind == "tablespaces" || node.kind == "tablespace") &&
        (node.tableProperties.value("tablespaceDdlUnavailable").toBool() ||
         oceanBaseCommunity.match(profile.serverVersion).hasMatch());
}

QVector<TablespaceAction> tablespaceActions(const ConnectionProfile& profile, const CatalogNode& node) {
    const auto family = tablespaceFamily(profile.driver);
    if (oceanBaseTablespaceDdlLimited(profile, node))
        return {};
    if (family == Family::Unsupported || family == Family::MariaDb || family == Family::GoldenDb || profile.readOnly || profile.http.enabled ||
        profile.driver == DatabaseKind::PolarDbXStandard)
        return {};
    if (profile.driver == DatabaseKind::PolarDbMySql &&
        QVersionNumber::fromString(profile.serverVersion) < QVersionNumber(5,7) &&
        !profile.serverVersion.isEmpty())
        return {};
    if (family==Family::GBase8a) {
        if (node.database.isEmpty() || isSystemCatalogNode(profile.driver,node)) return {};
        if (node.kind=="tablespaces") return {Action::Create};
        if (node.kind=="database") return {Action::SetDatabaseDefault};
        if (node.kind!="tablespace" || reserved(node,family)) return {};
        return node.tableProperties.value("default").toBool()?QVector<Action>{Action::ResizeMaxSize}:
            QVector<Action>{Action::ResizeMaxSize,Action::Drop};
    }
    if (node.kind == "tablespaces")
        return family == Family::OceanBaseMySql
            ? QVector<Action>{Action::Create,Action::Encrypt,Action::Decrypt,Action::Drop}
            : QVector<Action>{Action::Create};
    if (node.kind == "database" && supportsDatabaseTablespaceMove(profile.driver) && !node.database.isEmpty() &&
        node.database != "template0" && node.database != "template1" &&
        !isSystemCatalogNode(profile.driver,node) &&
        (profile.driver != DatabaseKind::OceanBase ||
         supportsOceanBaseMySqlDefaultTablespace(profile.serverVersion)))
        return {Action::SetDatabaseDefault};
    if ((family == Family::Oracle || family == Family::OceanBaseOracle || family == Family::Dameng ||
         family == Family::YashanDb || family==Family::Yugabyte || family==Family::PostgreSql) &&
        node.kind == "index" && !node.schema.isEmpty() &&
        !node.object.isEmpty() && !node.name.isEmpty() && !protectedSchema(profile.driver, node.schema))
        return {Action::MoveIndex};
    if (node.kind != "tablespace" || reserved(node, family) ||
        (usesRenamedPostgresCatalog(profile.driver) &&
         node.object.startsWith(PostgresCatalogNames(profile.driver).prefix,Qt::CaseInsensitive)))
        return {};
    if (family==Family::Yugabyte)
        return {Action::Rename,Action::SetReplicaPlacement,Action::SetReadReplicaPlacement,Action::SetOwner,Action::SetComment,Action::Drop};
    if (family == Family::PostgreSql) {
        QVector<Action> result{Action::Rename,Action::SetOwner,Action::SetComment};
        if (profile.driver==DatabaseKind::Kingbase) {
            if (node.tableProperties.value("status").toString()=="OFFLINE") return {Action::Online};
            result << Action::Offline << (node.tableProperties.value("readOnly").toBool() ? Action::ReadWrite : Action::ReadOnly);
        }
        if (profile.driver==DatabaseKind::PolarDbPostgres || profile.driver==DatabaseKind::IvorySql ||
            profile.driver==DatabaseKind::HighGo || usesGaussWireCatalog(profile.driver) ||
            usesPostgresCoordinator(profile.driver) || usesPostgresJdbcBindings(profile.driver)) result << Action::SetPlannerCost;
        if (hasGaussDatabaseNode(profile.driver) || usesGaussWireCatalog(profile.driver) || profile.driver==DatabaseKind::UxDb ||
            (profile.driver==DatabaseKind::Kingbase && !node.tableProperties.value("quotaSchema").toString().isEmpty()))
            result << Action::ResizeMaxSize;
        return result << Action::Drop;
    }
    if (family == Family::OceanBaseMySql)
        return node.tableProperties.value("encryptionId").toBool()
            ? QVector<Action>{} : QVector<Action>{Action::Encrypt,Action::Decrypt,Action::Drop};
    if (family == Family::OceanBaseOracle)
        return node.tableProperties.value("canEncrypt").toBool()
            ? QVector<Action>{Action::Encrypt, Action::Drop} : QVector<Action>{Action::Drop};
    if (family == Family::Oracle) {
        QVector<Action> result{Action::Rename};
        const bool online = node.tableProperties.value("status").toString() == "ONLINE";
        if (node.detail == "PERMANENT") {
            result << Action::Online << Action::Offline << Action::ReadOnly << Action::ReadWrite;
            if (online) result << Action::SetLogging << Action::SetForceLogging << Action::SetDatabaseDefault;
        }
        if (online && node.detail == "TEMPORARY") result << Action::SetDatabaseTemporaryDefault;
        if (node.detail == "PERMANENT" || node.detail == "TEMPORARY") {
            const bool smallfile = node.tableProperties.value("bigfile").toString() == "NO";
            if (online) result << Action::ConfigureFileGrowth << Action::ResizeFile;
            if (smallfile) {
                result << Action::AddFile;
                if (online && node.tableProperties.value("extents").toString() == "LOCAL") result << Action::DropFile;
            }
        }
        return result << Action::Drop;
    }
    if (family == Family::YashanDb) {
        const auto status = node.tableProperties.value("status").toString();
        if (node.detail != "PERMANENT" && node.detail != "TEMPORARY") return {};
        if (status == "OFFLINE") return {Action::Online};
        if (status != "ONLINE") return {};
        QVector<Action> actions{Action::Rename, Action::AddFile, Action::ConfigureFileGrowth, Action::ResizeFile, Action::DropFile};
        if (node.detail == "PERMANENT") actions << Action::Shrink << Action::Offline;
        return actions << Action::Drop;
    }
    if (family == Family::Db2) {
        QVector<Action> actions{Action::Rename};
        if (node.tableProperties.value("db2Prefetch").isValid())
            actions << Action::SetDb2Prefetch;
        if (!node.tableProperties.value("db2Growth").toList().isEmpty())
            actions << Action::ConfigureDb2Growth;
        return actions << Action::DropWithContents;
    }
    if (family == Family::Dameng) {
        QVector<Action> result{Action::Rename, Action::Drop};
        const auto status = node.tableProperties.value("status").toString();
        if (status == "ONLINE") {
            result << Action::Offline << Action::AddFile;
            if (node.detail == "PERMANENT") {
                result << Action::ConfigureFileGrowth << Action::ResizeFile;
                if (node.tableProperties.value("files").toInt() > 1) result << Action::DropFile;
                if (node.tableProperties.value("fileLimit").toInt() >= 64) result << Action::SetFileLimit;
            }
        } else if (status == "OFFLINE" || status == "RES_OFFLINE") {
            result << Action::Online;
            if (status == "OFFLINE") result << Action::RenameFile;
        }
        return result;
    }
    QVector<Action> result;
    if (node.tableProperties["canRename"].toBool())
        result << Action::Rename;
    if (node.tableProperties["canEncrypt"].toBool())
        result << Action::Encrypt << Action::Decrypt;
    if (node.tableProperties["maxAutoExtendMiB"].toInt() > 0)
        result << Action::SetAutoExtendSize;
    return result << Action::Drop;
}

QStringList tablespacePlannerOptions(DatabaseKind driver) {
    QStringList options{"seq_page_cost", "random_page_cost"};
    if (driver==DatabaseKind::Cloudberry) return options;
    if (!hasGaussDatabaseNode(driver) && !usesGaussWireCatalog(driver)) options << "effective_io_concurrency";
    if (!hasGaussDatabaseNode(driver) && !usesRenamedPostgresCatalog(driver) && driver!=DatabaseKind::HighGo && !usesGaussWireCatalog(driver) && driver!=DatabaseKind::OpenTenBase) options << "maintenance_io_concurrency";
    return options;
}

QString tablespaceActionName(TablespaceAction action) {
    switch (action) {
    case Action::ConfigureDb2Growth: return "设置表空间自动增长";
    case Action::SetDb2Prefetch: return "设置表空间预取";
    case Action::SetPlannerCost: return "修改表空间规划参数";
    case Action::ResizeMaxSize: return "调整表空间容量上限";
    case Action::SetReplicaPlacement: return "设置主副本放置";
    case Action::SetReadReplicaPlacement: return "设置只读副本放置";
    case Action::SetAutoExtendSize: return "调整自动扩展步长";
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
    case Action::SetDatabaseTemporaryDefault: return "设为数据库默认临时表空间";
    case Action::SetLogging: return "设置默认日志模式";
    case Action::SetForceLogging: return "设置强制日志";
    case Action::ResizeFile: return "调整文件大小";
    case Action::Shrink: return "收缩表空间";
    case Action::RenameFile: return "重命名数据文件";
    case Action::SetFileLimit: return "修改数据文件数量上限";
    case Action::DropFile: return "删除空文件";
    case Action::MoveIndex: return "设置索引表空间";
    case Action::Encrypt: return "启用加密";
    case Action::Decrypt: return "关闭加密";
    }
    return {};
}

QString tablespaceSql(const ConnectionProfile& profile, const CatalogNode& node, const TablespaceRequest& request) {
    const auto family = tablespaceFamily(profile.driver);
    if (!tablespaceActions(profile, node).contains(request.action))
        fail("当前表空间或连接不支持此操作");
    if (family==Family::GBase8a) {
        const auto name=request.action==Action::Create || request.action==Action::SetDatabaseDefault?request.name:node.object;
        if (!QRegularExpression(R"(^[A-Za-z_][A-Za-z0-9_]{0,63}$)").match(name).hasMatch())
            fail("请输入有效的 GBase 8a 表空间名称。");
        const auto qualified=quoteIdentifier(node.database,profile.driver)+"."+quoteIdentifier(name,profile.driver);
        auto maximum=request.maxSize.simplified().toUpper();
        maximum.remove(' ');
        if (!maximum.isEmpty() && !QRegularExpression(R"(^[1-9][0-9]{0,11}[KMG]$)").match(maximum).hasMatch())
            fail("容量上限请使用 K、M 或 G，例如 10G。");
        if (request.action==Action::Create) {
            if (request.location.trimmed().isEmpty()) fail("请填写服务器数据目录。");
            return "CREATE TABLESPACE "+qualified+" DATADIR "+olapString(request.location)+
                (maximum.isEmpty()?QString{}:" MAXSIZE "+maximum);
        }
        if (request.action==Action::ResizeMaxSize) {
            if (maximum.isEmpty()) fail("请填写新的容量上限。");
            return "ALTER TABLESPACE "+qualified+" MAXSIZE "+maximum;
        }
        if (request.action==Action::SetDatabaseDefault) {
            if (request.expectedDefault.isEmpty() || request.expectedDefault.compare(name,Qt::CaseInsensitive)==0)
                fail("请选择不同的目标表空间。");
            return "USE "+qualified+" AS DEFAULT TABLESPACE";
        }
        if (request.confirmation!=node.object) fail("请输入完整表空间名确认删除。");
        return "DROP TABLESPACE "+qualified;
    }
    if (request.action == Action::MoveIndex) {
        if (request.indexIdentity.isEmpty() || request.indexOwner.isEmpty() ||
            request.name == request.expectedIndexTablespace)
            fail("请选择索引段和不同的目标表空间。");
        if (protectedSchema(profile.driver, request.indexOwner)) fail("此菜单只操作用户索引。");
        if (family==Family::PostgreSql || family==Family::Yugabyte) {
            if (request.indexStorageKind != IndexStorageKind::Index || !request.indexSegment.isEmpty() ||
                request.expectedIndexTablespace.isEmpty() || request.name == PostgresCatalogNames(profile.driver).prefix+"global" || node.schema != request.indexOwner)
                fail("请选择普通用户索引和有效的目标表空间。");
            return "ALTER INDEX " + identifier(node.schema, profile) + '.' + identifier(node.name, profile) +
                " SET TABLESPACE " + identifier(request.name, profile);
        }
        if (family == Family::Dameng) {
            if (request.indexStorageKind != IndexStorageKind::Index || !request.indexSegment.isEmpty() ||
                request.expectedIndexTablespace.isEmpty() || request.indexDefinition.isEmpty())
                fail("请选择完整的达梦索引和目标表空间。");
            return damengIndexPlacement(request.indexDefinition, request.name, profile);
        }
        if (family == Family::OceanBaseOracle) {
            if (request.indexStorageKind != IndexStorageKind::Index || !request.indexSegment.isEmpty())
                fail("OceanBase 按索引设置表空间。");
            return "ALTER INDEX " + quoteIdentifier(request.indexOwner, profile.driver) + '.' +
                quoteIdentifier(node.name, profile.driver) + " TABLESPACE " + identifier(request.name, profile);
        }
        if (request.expectedIndexTablespace.isEmpty()) fail("索引段缺少当前表空间。");
        QString segment;
        if (request.indexStorageKind == IndexStorageKind::Partition)
            segment = " PARTITION " + identifier(request.indexSegment, profile);
        else if (request.indexStorageKind == IndexStorageKind::Subpartition)
            segment = " SUBPARTITION " + identifier(request.indexSegment, profile);
        else if (!request.indexSegment.isEmpty()) fail("索引段设置不完整。");
        return "ALTER INDEX " + identifier(request.indexOwner, profile) + '.' + identifier(node.name, profile) +
            " REBUILD" + segment + " TABLESPACE " + identifier(request.name, profile);
    }
    if (request.action == Action::SetDatabaseDefault && node.kind == "database") {
        if (family == Family::OceanBaseMySql) {
            if (request.expectedDatabase.isEmpty()) fail("未能确认当前数据库定义。");
            if (request.name == request.expectedDefault) fail("默认表空间设置已生效。");
            return "ALTER DATABASE " + identifier(node.database,profile) + " DEFAULT TABLESPACE " +
                (request.name.isEmpty() ? "NULL" : identifier(request.name,profile));
        }
        if (request.expectedDefault.isEmpty() || request.expectedDatabase.isEmpty()) fail("未能确认当前默认表空间。");
        if (request.name == request.expectedDefault) fail("此表空间已是数据库默认表空间。");
        if (request.name == PostgresCatalogNames(profile.driver).prefix+"global") fail("全局系统表空间不能作为数据库默认表空间。");
        if (family==Family::Yugabyte) {
            identifier(request.name,profile);
            return "ALTER DATABASE "+identifier(node.database,profile)+" SET default_tablespace TO "+
                literal(request.name,family);
        }
        return "ALTER DATABASE " + identifier(node.database, profile) + " SET TABLESPACE " + identifier(request.name, profile);
    }
    if (family == Family::OceanBaseMySql && (node.kind == "tablespaces" || node.kind == "tablespace")) {
        const auto target = node.kind == "tablespaces" ? request.name : node.object;
        const auto name = identifier(target,profile);
        if (oracleSystemSpace(target) || target.compare("temp",Qt::CaseInsensitive)==0)
            fail("请选择用户表空间。");
        if (request.action == Action::Drop) {
            if (request.confirmation != target) fail("请输入完整表空间名称确认删除。");
            return "DROP TABLESPACE " + name;
        }
        const bool create = request.action == Action::Create;
        const auto encryption = request.action == Action::Decrypt ? QString("N") : request.encryption.toUpper();
        if (create && encryption.isEmpty()) return "CREATE TABLESPACE " + name;
        const QStringList algorithms{"N","Y","AES-256","AES-256-GCM","AES-128","AES-128-GCM",
                                     "AES-192","AES-192-GCM","SM4-CBC","SM4-GCM"};
        if (!algorithms.contains(encryption)) fail("请选择有效的 OceanBase 表空间加密方式。");
        return QString(create ? "CREATE TABLESPACE " : "ALTER TABLESPACE ") + name +
            " ENCRYPTION=" + literal(encryption,family);
    }
    if (usesRenamedPostgresCatalog(profile.driver) && (request.action==Action::Create || request.action==Action::Rename) &&
        request.name.startsWith(PostgresCatalogNames(profile.driver).prefix,Qt::CaseInsensitive))
        fail("此表空间前缀由系统保留。");
    if (profile.driver==DatabaseKind::Cloudberry && (request.action==Action::Create || request.action==Action::Rename) &&
        (request.name.startsWith("pg_",Qt::CaseInsensitive) || request.name.startsWith("gp_",Qt::CaseInsensitive)))
        fail("Cloudberry 保留 pg_ 和 gp_ 表空间前缀。");
    const auto name = identifier(request.action == Action::Create ? request.name : node.object, profile);
    const auto alter = "ALTER TABLESPACE " + name;
    if (request.action==Action::SetPlannerCost) {
        const auto key=request.plannerOption;
        if (!tablespacePlannerOptions(profile.driver).contains(key)) fail("请选择有效的规划参数。");
        const auto value=request.plannerValue.trimmed();
        if (value.isEmpty()) return alter+" RESET ("+key+")";
        static const QRegularExpression decimal(R"(\A[0-9]{1,9}(?:\.[0-9]{1,9})?\z)");
        static const QRegularExpression integer(R"(\A[0-9]{1,4}\z)");
        if (key.endsWith("_concurrency") ? !integer.match(value).hasMatch() || value.toInt()>1000 :
                                          !decimal.match(value).hasMatch())
            fail("请输入服务器支持的非负规划参数值。");
        return alter+" SET ("+key+" = "+value+")";
    }
    const auto maxSize = [&] {
        const auto value = request.maxSize.trimmed().toUpper();
        if (value.isEmpty() || value == "UNLIMITED") return QString("UNLIMITED");
        static const QRegularExpression size(R"(\A([1-9][0-9]{0,15})\s*([KMGTP])B?\z)");
        static const QStringList units{"KB", "MB", "GB", "TB", "PB"};
        const auto found = size.match(value);
        if (!found.hasMatch()) fail("请输入带 KB、MB、GB、TB 或 PB 单位的正整数，或填写 UNLIMITED。");
        const auto unit = units.indexOf(found.captured(2)+"B");
        if (found.captured(1).toULongLong() > (9007199254740991ULL >> (unit * 10)))
            fail("容量上限超出服务器支持的范围。");
        return literal(found.captured(1) + found.captured(2) + (profile.driver==DatabaseKind::Vastbase ? "" : "B"), family);
    };
    const auto fileSize = [&](const QString& prefix = " SIZE ") {
        if (request.sizeMiB < 1 || request.sizeMiB > 1048576)
            fail("文件大小必须在 1 到 1048576 MiB 之间");
        return prefix + QString::number(request.sizeMiB) + (family == Family::Dameng ? "" : "M");
    };
    const auto location = [&] {
        const auto value = request.location.trimmed();
        if (value.isEmpty() || value.size() > 2048)
            fail("请填写数据库服务器上的目录或文件路径");
        return literal(value, family);
    };
    if (family == Family::OceanBaseOracle && (request.action == Action::Create || request.action == Action::Encrypt)) {
        const QStringList algorithms{"AES-256", "AES-128", "AES-192", "SM4-CBC"};
        const auto encryption = request.encryption.trimmed().toUpper();
        const bool create = request.action == Action::Create;
        if (create && encryption.isEmpty()) return "CREATE TABLESPACE " + name;
        if (!algorithms.contains(encryption)) fail("请选择 OceanBase 支持的加密算法。");
        return (create ? "CREATE TABLESPACE " + name : alter) + " ENCRYPTION USING " + literal(encryption, family);
    }
    switch (request.action) {
    case Action::SetDb2Prefetch: {
        const auto value = request.plannerValue.trimmed().toUpper();
        if (value=="AUTOMATIC") return alter+" PREFETCHSIZE AUTOMATIC";
        static const QRegularExpression digits(R"(\A[0-9]{1,5}\z)");
        if (!digits.match(value).hasMatch() || value.toInt()>32767)
            fail("请输入 0 至 32767 页，或 AUTOMATIC。");
        return alter+" PREFETCHSIZE "+QString::number(value.toInt());
    }
    case Action::ConfigureDb2Growth: {
        const auto size = [](QString input, bool perCent) -> QString {
            input = input.trimmed().toUpper();
            if (input.isEmpty()) return {};
            if (!perCent && (input == "NONE" || input == "UNLIMITED")) return "NONE";
            static const QRegularExpression quantity(R"(\A([1-9][0-9]{0,9})\s*([KMG])B?\z)");
            static const QRegularExpression proportion(R"(\A([1-9][0-9]{0,2})\s*(?:%|PERCENT)\z)");
            const auto percent = proportion.match(input);
            if (perCent && percent.hasMatch() && percent.captured(1).toInt() <= 100)
                return percent.captured(1) + " PERCENT";
            const auto match = quantity.match(input);
            if (!match.hasMatch() || match.captured(1).toLongLong() > 2147483647)
                fail(perCent ? "请输入带 K、M、G 单位的增长量，或 1% 至 100%。"
                             : "请输入带 K、M、G 单位的容量上限，或 NONE。");
            return match.captured(1) + " " + match.captured(2);
        };
        if (!request.autoExtend) return alter + " AUTORESIZE NO";
        const auto step = size(request.db2IncreaseSize, true);
        const auto maximum = size(request.maxSize, false);
        return alter + " AUTORESIZE YES" + (step.isEmpty() ? QString{} : " INCREASESIZE " + step) +
            (maximum.isEmpty() ? QString{} : " MAXSIZE " + maximum);
    }
    case Action::SetPlannerCost: break;
    case Action::ResizeMaxSize:
        if (profile.driver==DatabaseKind::UxDb) {
            const auto value=request.maxSize.trimmed().toUpper();
            if (value.isEmpty() || value=="UNLIMITED") return alter+" RESET (max_space_size)";
            static const QRegularExpression uxSize(R"(\A([1-9][0-9]{0,15})\s*([KMGT])B?\z)");
            const auto match=uxSize.match(value);
            if (!match.hasMatch()) fail("请输入以 K、M、G 或 T 为单位的正整数。");
            const auto shift=10*(1+QString("KMGT").indexOf(match.captured(2)));
            if (match.captured(1).toULongLong()>(9007199254740991ULL>>shift))
                fail("容量上限超出服务器支持的范围。");
            return alter+" SET (max_space_size = "+literal(match.captured(1)+match.captured(2),family)+")";
        }
        if (profile.driver==DatabaseKind::Kingbase) {
            bool validOid=false;
            const auto oid=node.key.toUInt(&validOid);
            if (!validOid || !oid) fail("表空间标识无效，请刷新目录。");
            const auto api=identifier(node.tableProperties.value("quotaSchema").toString(),profile)+'.';
            const auto value=request.maxSize.trimmed().toUpper();
            const auto target=QString::number(oid)+"::oid";
            if (value.isEmpty() || value=="UNLIMITED") return "CALL "+api+"remove_space_quota("+target+")";
            static const QRegularExpression units(R"(\A([1-9][0-9]{0,15})\s*(B|KB|MB|GB|TB|PB)\z)");
            const auto match=units.match(value);
            if (!match.hasMatch()) fail("请输入带 B、KB、MB、GB、TB 或 PB 单位的正整数。");
            const auto shift=10*QStringList{"B","KB","MB","GB","TB","PB"}.indexOf(match.captured(2));
            const auto count=match.captured(1).toULongLong();
            if (count>(9007199254740991ULL>>shift)) fail("容量上限超出服务器支持的范围。");
            return "SELECT "+api+"set_space_quota("+target+","+QString::number(count<<shift)+")";
        }
        return alter + " RESIZE MAXSIZE " + maxSize();
    case Action::SetReplicaPlacement:
    case Action::SetReadReplicaPlacement: {
        const bool readReplica=request.action==Action::SetReadReplicaPlacement;
        const auto option=readReplica?QString("read_replica_placement"):QString("replica_placement");
        const auto value=replicaPlacementJson(readReplica?request.readReplicaPlacement:request.replicaPlacement,readReplica);
        const auto current=node.tableProperties.value(readReplica?"readReplicaPlacement":"replicaPlacement").toString();
        if (value==replicaPlacementJson(current,readReplica)) fail("当前副本放置已相同。");
        if (value.isEmpty()) {
            if (!readReplica && !node.tableProperties.value("readReplicaPlacement").toString().isEmpty())
                fail("请先清除只读副本放置。");
            return alter+" RESET ("+option+")";
        }
        if (readReplica && node.tableProperties.value("replicaPlacement").toString().isEmpty())
            fail("请先设置主副本放置。");
        return alter+" SET ("+option+" = "+literal(value,family)+")";
    }
    case Action::Create:
        if (family==Family::Yugabyte) {
            const auto live=replicaPlacementJson(request.replicaPlacement,false);
            const auto readReplica=replicaPlacementJson(request.readReplicaPlacement,true);
            if (live.isEmpty() && !readReplica.isEmpty()) fail("只读副本需要主副本放置。");
            if (live.isEmpty()) return "CREATE TABLESPACE "+name;
            const auto clause=readReplica.isEmpty() ? QString{} : ", read_replica_placement = "+literal(readReplica,family);
            return "CREATE TABLESPACE "+name+" WITH (replica_placement = "+literal(live,family)+clause+")";
        }
        if (family == Family::PostgreSql) {
            const bool relative = (usesGaussJdbc(profile.driver) || profile.driver==DatabaseKind::GBase8c) && request.relative;
            if (relative) {
                const auto parts = request.location.trimmed().split('/');
                if (parts.size() > 2 || std::any_of(parts.cbegin(), parts.cend(), [](const auto& part) {
                        return part.trimmed().isEmpty() || part == "." || part == ".." || part.contains('\\');
                    }))
                    fail("相对目录最多两级，且不能包含上级目录");
            }
            const auto quota = (hasGaussDatabaseNode(profile.driver) || usesGaussWireCatalog(profile.driver)) ? maxSize() : QString("UNLIMITED");
            QString segmentClause;
            if (profile.driver==DatabaseKind::Cloudberry) {
                const auto validatePath=[](const QString& path) {
                    if (!path.startsWith('/') || path.size()>2048 || path.contains(QChar(0)) || path.contains('\''))
                        fail("Cloudberry 表空间需要服务器上的绝对目录，路径不能含单引号。");
                };
                validatePath(request.location.trimmed());
                const auto lines=request.segmentLocations.split('\n',Qt::SkipEmptyParts);
                QStringList overrides;
                QSet<int> used;
                if (lines.size()>256) fail("每次最多设置 256 个分段路径。");
                for (const auto& item:lines) {
                    const auto line=item.trimmed();
                    if (line.isEmpty()) continue;
                    const auto separator=line.indexOf('=');
                    const auto raw=line.left(separator).trimmed();
                    const auto path=line.mid(separator+1).trimmed();
                    static const QRegularExpression idPattern(R"(\A(?:0|[1-9][0-9]{0,4})\z)");
                    const auto id=raw.toInt();
                    if (separator<1 || !idPattern.match(raw).hasMatch() || id>32767 || used.contains(id))
                        fail("每行使用唯一的非负内容 ID 和目录，格式为 0=/data/ts0。");
                    validatePath(path);
                    used.insert(id);
                    overrides<<"content"+QString::number(id)+"="+literal(path,family);
                }
                if (!overrides.isEmpty()) segmentClause=" WITH ("+overrides.join(", ")+")";
            }
            return "CREATE TABLESPACE " + name + (request.owner.isEmpty() ? QString{} : " OWNER " +
                identifier(request.owner, profile)) + (relative ? " RELATIVE LOCATION " : " LOCATION ") + location() +
                (quota == "UNLIMITED" ? QString{} : " MAXSIZE " + quota) + segmentClause;
        }
        if (family == Family::MySql)
            return mysqlTablespaceCreate(name, location());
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
        if (family == Family::YashanDb)
            return QString(request.temporary ? "CREATE TEMPORARY TABLESPACE " : "CREATE TABLESPACE ") + name +
                (request.temporary ? " TEMPFILE " : " DATAFILE ") + location() + fileSize();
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
    case Action::SetAutoExtendSize: {
        const auto step = request.sizeMiB;
        if (step < 0 || step > node.tableProperties.value("maxAutoExtendMiB").toInt() || step % 4)
            fail("扩展步长须为 4 MiB 的倍数。填 0 使用服务器默认步长。");
        return alter + " AUTOEXTEND_SIZE = " + (step == 0 ? QString("0") : QString::number(step) + 'M');
    }
    case Action::Shrink: return alter + " SHRINK SPACE" + fileSize(" KEEP ");
    case Action::Online: return alter + " ONLINE";
    case Action::Offline: return alter + ((family == Family::Dameng || profile.driver==DatabaseKind::Kingbase) ? " OFFLINE" : " OFFLINE NORMAL");
    case Action::ReadOnly: return alter + " READ ONLY";
    case Action::ReadWrite: return alter + " READ WRITE";
    case Action::AddFile:
        return alter + (node.detail == "TEMPORARY" ? " ADD TEMPFILE " : " ADD DATAFILE ") + location() + fileSize();
    case Action::SetFileLimit:
        if (request.fileLimit < std::max(64, node.tableProperties.value("files").toInt()) || request.fileLimit > 8191)
            fail("文件数量上限必须在 64 到 8191 之间，且不小于当前文件数。");
        return alter + " FILE LIMIT " + QString::number(request.fileLimit);
    case Action::ResizeFile:
    case Action::RenameFile:
    case Action::DropFile:
    case Action::ConfigureFileGrowth: {
        if (request.fileIdentity.isEmpty() || request.location.isEmpty() || request.location.size() > 2048)
            fail("请从目录选择要设置的数据文件");
        const auto path = literal(request.location, family);
        const QString fileType = node.detail == "TEMPORARY" ? " TEMPFILE " : " DATAFILE ";
        const QString storage = family == Family::Dameng ? alter + " DATAFILE " + path :
            node.tableProperties["bigfile"].toString() == "YES" ? alter :
            "ALTER DATABASE" + fileType + path;
        if (request.action == Action::DropFile) {
            if (request.confirmation != request.location) fail("请输入完整服务器文件路径以确认删除。");
            return alter + " DROP" + fileType + path;
        }
        if (request.action == Action::RenameFile) {
            if (request.newFilePath.trimmed().isEmpty() || request.newFilePath.size() > 2048 ||
                request.newFilePath == request.location)
                fail("请填写不同的服务器数据文件路径。");
            return alter + " RENAME DATAFILE " + path + " TO " + literal(request.newFilePath, family);
        }
        if (request.action == Action::ResizeFile) {
            if (request.sizeMiB < 1 || request.sizeMiB > 67108864) fail("请选择有效的文件大小。");
            if (family == Family::Dameng)
                return alter + " RESIZE DATAFILE " + path + " TO " + QString::number(request.sizeMiB);
            return storage + " RESIZE " + QString::number(request.sizeMiB) + "M";
        }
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
    case Action::SetDatabaseTemporaryDefault: {
        if (request.expectedDefault.isEmpty()) fail("未能确认当前默认表空间。");
        if (request.expectedDefault == node.object) fail("此表空间已是数据库默认表空间。");
        const auto prefix = request.expectedDatabase.toInt() > 2 ? "ALTER PLUGGABLE DATABASE" : "ALTER DATABASE";
        return QString(prefix) + (request.action == Action::SetDatabaseTemporaryDefault ?
            " DEFAULT TEMPORARY TABLESPACE " : " DEFAULT TABLESPACE ") + name;
    }
    case Action::SetLogging: return alter + (request.enableSetting ? " LOGGING" : " NOLOGGING");
    case Action::SetForceLogging: return alter + (request.enableSetting ? " FORCE LOGGING" : " NO FORCE LOGGING");
    case Action::Encrypt: return alter + " ENCRYPTION='Y'";
    case Action::Decrypt: return alter + " ENCRYPTION='N'";
    case Action::MoveIndex: break;
    }
    fail("无效的表空间操作");
}

bool oceanBaseCommunityTablespaceDdlUnavailable(Database& db, const Cancellation& cancel) {
    try {
        const auto version = db.execute("SELECT VERSION()", {1, 4096, 1024}, cancel);
        return version.error.isEmpty() && !version.cancelled &&
            oceanBaseCommunity.match(version.rows.value(0).value(0).toString()).hasMatch();
    } catch (const std::exception&) {
        return false;
    }
}

CatalogResult loadTablespaces(Database& db, const ConnectionProfile& profile, const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto entries = spaces(db, profile, cancel);
        result.nodes = entries.nodes;
        if (profile.driver == DatabaseKind::OceanBase && oceanBaseCommunityTablespaceDdlUnavailable(db, cancel))
            for (auto& node : result.nodes)
                node.tableProperties["tablespaceDdlUnavailable"] = true;
        result.truncated = entries.truncated;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}

QString readMariaDbTableTablespace(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "table" || node.database.isEmpty() || node.object.isEmpty()) return {};
    const auto result = read(db, "SELECT DISTINCT t.SPACE,s.NAME,t.NAME,n.target "
        "FROM information_schema.INNODB_SYS_TABLES t "
        "LEFT JOIN information_schema.INNODB_SYS_TABLESPACES s ON s.SPACE=t.SPACE "
        "CROSS JOIN (SELECT CONCAT(CAST(CONVERT(? USING filename) AS BINARY),"
        "'/',CAST(CONVERT(? USING filename) AS BINARY)) AS target) n "
        "WHERE BINARY t.NAME=n.target OR (LEFT(BINARY t.NAME,LENGTH(n.target))=n.target "
        "AND LOWER(SUBSTRING(t.NAME,LENGTH(n.target)+1,3))='#p#') "
        "ORDER BY t.SPACE", cancel, {node.database, node.object}, 250);
    if (result.truncated || result.cellTruncated)
        fail("未能完整确认 MariaDB 表所属表空间。");
    QStringList spaces;
    for (const auto& row : result.rows) {
        if (row[0].toULongLong() == 0) spaces << "InnoDB 系统表空间";
        else if (row[1].isNull()) continue;
        else if (row[2].toString() == row[3].toString()) spaces << node.database + '.' + node.object;
        else spaces << row[1].toString();
    }
    spaces.removeDuplicates();
    return spaces.join("，");
}

QString readMySqlTableTablespace(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const bool modern = mysqlVersion(db.serverVersion()) >= QVersionNumber(8, 0);
    const QString target = "CAST(CONCAT(IF(@@lower_case_table_names=0,?,LOWER(?)),"
        "'/',IF(@@lower_case_table_names=0,?,LOWER(?))) AS BINARY)";
    // MySQL 8 exposes decoded names here, including multibyte names and partitions.
    // The internal filename character set is unavailable to SQL expressions.
    const auto result = read(db, modern
        ? "SELECT SPACE,NAME,SPACE_TYPE FROM information_schema.INNODB_TABLESPACES "
          "CROSS JOIN (SELECT " + target + " AS target) n "
          "WHERE BINARY NAME=n.target OR (SPACE_TYPE='Single' AND "
          "LEFT(BINARY NAME,LENGTH(n.target))=n.target "
          "AND LOWER(SUBSTRING(BINARY NAME,LENGTH(n.target)+1,3))='#p#') "
          "ORDER BY SPACE"
        : "SELECT DISTINCT t.SPACE,s.NAME,s.SPACE_TYPE FROM information_schema.INNODB_SYS_TABLES t "
          "LEFT JOIN information_schema.INNODB_SYS_TABLESPACES s ON s.SPACE=t.SPACE "
          "CROSS JOIN (SELECT " + target + " AS target) n "
          "WHERE BINARY t.NAME=n.target OR (LEFT(BINARY t.NAME,LENGTH(n.target))=n.target "
          "AND LOWER(SUBSTRING(BINARY t.NAME,LENGTH(n.target)+1,3))='#p#') ORDER BY t.SPACE",
        cancel, {node.database,node.database,node.object,node.object}, 250);
    if (result.truncated || result.cellTruncated) fail("未能完整确认 MySQL 表所属表空间");
    QStringList spaces;
    for (const auto& row : result.rows) {
        if (row[0].toULongLong() == 0) spaces << "innodb_system（系统表空间）";
        else if (row[2].toString() == "Single") spaces << "独立表空间 · " + row[1].toString();
        else if (!row[1].isNull()) spaces << row[1].toString();
    }
    spaces.removeDuplicates();
    return spaces.join("，");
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
        add("名称", node.name);
        add("对象类型", "表空间");
        add("连接", profile.name);
        add("用途", node.detail);
        if (reserved(node, family)) add("系统表空间", "是");
        if (family==Family::GBase8a) {
            add("数据库",node.database);
            add("存储目录",fields.value("location"));
            add("当前默认表空间",fields.value("default").toBool()?"是":"否");
            return result;
        }
        if (family==Family::Yugabyte) {
            add("所有者",fields["owner"]);
            add("主副本放置",fields.value("replicaPlacement").toString().isEmpty() ?
                QVariant("集群默认") : fields.value("replicaPlacement"));
            add("只读副本放置",fields["readReplicaPlacement"]);
            add("注释",node.comment);
            const auto relations=read(db,"SELECT n.nspname,c.relname,CASE WHEN c.relkind IN ('r','i','m') "
                "THEN (SELECT p.num_tablets FROM pg_catalog.yb_table_properties(c.oid) p) END "
                "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                "WHERE c.reltablespace=$1::oid AND c.relkind IN ('r','i','m','p','I') "
                "AND n.nspname NOT IN ('pg_catalog','information_schema','pg_toast') ORDER BY 1,2",
                cancel,{node.key},250);
            for (const auto& row:relations.rows) {
                auto label=row.value(0).toString()+'.'+row.value(1).toString();
                if (!row.value(2).isNull()) label+=QString(" · %1 Tablet").arg(row.value(2).toLongLong());
                add("当前库关联对象",label);
            }
            if (relations.truncated) result.warning="仅显示当前数据库中的前 250 个对象。";
        } else if (family == Family::PostgreSql) {
            add("所有者", fields["owner"]);
            add("服务器目录", fields["location"]);
            {
                if (fields.value("location").toString().isEmpty())
                    add("服务器目录", node.name == PostgresCatalogNames(profile.driver).prefix+"global" ? "PGDATA/global" : "PGDATA/base");
                try {
                    const PostgresCatalogNames names(profile.driver);
                    const auto usage = read(db, "SELECT "+names.object("tablespace_size")+"(" +
                        QString(usesPostgresJdbcBindings(profile.driver) ? "CAST(? AS oid)" : "$1::oid") + ")::text,"+
                        names.builtin("current_database")+"(),current_setting('block_size')", cancel, {node.key}, 1);
                    const auto row = usage.rows.value(0);
                    add("占用空间（字节）", row.value(0));
                    add("文件所属数据库", row.value(1));
                    add("数据库块大小（字节）", row.value(2));
                } catch (const std::exception& error) {
                    if (cancel->load()) throw;
                    result.warning = "无法读取表空间总占用。\n" + QString::fromUtf8(error.what());
                }
            }
            add("存储参数", fields["options"]);
            if (profile.driver==DatabaseKind::UxDb) {
                add("容量上限", fields["maxSize"]);
                const auto enabled=read(db,"SELECT current_setting('enable_resource_limit',true)",cancel,{},1);
                add("限额检查",enabled.rows.value(0).value(0));
            }
            if (profile.driver==DatabaseKind::Kingbase) {
                add("状态",fields["status"]);
                add("只读",fields.value("readOnly").toBool() ? "是" : "否");
                add("容量上限",fields["maxSize"]);
                if (fields.contains("quotaSchema")) {
                    const auto settings=read(db,"SELECT current_setting('spacequota.enable',true),"
                        "current_setting('spacequota.fullwarningtype',true)",cancel,{},1).rows.value(0);
                    add("配额检查", settings.value(0));
                    add("超限处理", settings.value(1).toString()=="1" ? "终止" : "警告");
                }
            }
            add("注释", node.comment);
        } else if (family == Family::Oracle) {
            add("状态", fields["status"]);
            add("日志模式", fields["logging"]);
            add("强制日志", fields["forceLogging"]);
            add("大文件表空间", fields["bigfile"]);
            add("块大小（字节）", fields["blockSize"]);
            add("区管理", fields["extents"]);
            add("段空间管理", fields["segments"]);
            if (node.detail == "PERMANENT" || node.detail == "TEMPORARY") {
                try {
                    const bool temporary = node.detail == "TEMPORARY";
                    const auto [currentDefault, container] = oracleDefaultTablespace(db, temporary, cancel);
                    result.settings["databaseDefault"] = currentDefault;
                    result.settings["databaseIdentity"] = container;
                    add(temporary ? "数据库默认临时表空间" : "数据库默认表空间", currentDefault == node.object ? "是" : "否");
                } catch (const std::exception& error) {
                    if (cancel->load()) throw;
                    result.warning = "无法读取数据库默认表空间。\n" + QString::fromUtf8(error.what());
                }
            }
        } else if (family == Family::GoldenDb) {
            add("状态", fields["status"]);
        } else if (family == Family::YashanDb) {
            add("表空间 ID", node.key);
            add("状态", fields["status"]);
            add("块大小（字节）", fields["blockSize"]);
            add("容量（字节）", fields["bytes"]);
            add("空闲空间（字节）", fields["freeBytes"]);
            add("容量上限（字节）", fields["maxBytes"]);
            add("区分配方式", fields["extents"]);
            add("日志模式", fields["logging"]);
            add("加密", fields["encryption"]);
            add("压缩", fields["compression"]);
        } else if (family == Family::OceanBaseMySql) {
            add("表空间 ID", node.key);
            QVariantMap encryption = fields;
            if (!fields.value("encryptionId").toBool()) {
                try {
                    const auto info = read(db,
                        "SELECT ENCRYPTIONALG,ENCRYPTED,STATUS FROM oceanbase.V$ENCRYPTED_TABLESPACES "
                        "WHERE TABLESPACE_ID=?",cancel,{node.key},2);
                    if (info.rows.size()==1 && !info.truncated && !info.cellTruncated) {
                        encryption["encryption"] = info.rows.front().value(0);
                        encryption["encrypted"] = info.rows.front().value(1);
                        encryption["status"] = info.rows.front().value(2);
                    }
                } catch (const std::exception&) {
                    if (cancel->load()) throw;
                }
            }
            add("加密算法", encryption["encryption"]);
            add("已完成加密", encryption["encrypted"]);
            add("状态", encryption["status"]);
            add("存储方式", "OceanBase 租户管理数据文件");
        } else if (family == Family::OceanBaseOracle) {
            add("加密", fields["encryption"]);
            add("默认压缩", fields["compression"]);
            add("存储方式", "OceanBase 租户管理数据文件");
        } else if (family == Family::MariaDb) {
            add("数据库", node.database);
            add("表空间 ID", node.key);
            add("页大小（字节）", fields["pageSize"]);
            add("行格式", fields["rowFormat"]);
            add("文件大小（字节）", fields["bytes"]);
            add("已分配（字节）", fields["allocated"]);
            add("数据文件", fields["dataFile"]);
        } else if (family == Family::Db2) {
            add("所有者", fields["owner"]);
            add("存储管理", fields["storage"]);
            add("页大小（字节）", fields["pageSize"]);
            add("区大小（页数）", fields["extentSize"]);
            add("缓冲池 ID", fields["bufferPoolId"]);
            if (fields.value("db2Prefetch").isValid())
                add("预取页数", fields.value("db2Prefetch").toInt()<0 ? QVariant("自动") : fields.value("db2Prefetch"));
            for (const auto& value : fields.value("db2Growth").toList()) {
                const auto row = value.toList();
                const auto prefix = QString("成员 %1 · ").arg(row.value(0).toString());
                const bool autoResize = row.value(3).toBool();
                add(prefix + "自动增长", autoResize ? "是" : "否");
                if (!autoResize) continue;
                const auto step = row.value(4).toLongLong();
                const auto percent = row.value(5).toInt();
                const auto limit = row.value(6).toLongLong();
                add(prefix + "增长量", percent > 0 ? QString::number(percent) + "%" :
                    step > 0 ? QString::number(step) + " 字节" : QString("自动"));
                add(prefix + "增长上限", limit < 0 ? QString("不限") : QString::number(limit) + " 字节");
            }
        } else if (family == Family::Dameng) {
            add("状态", fields["status"]);
            add("总页数", fields["pages"]);
            add("文件数", fields["files"]);
            if (fields["fileLimit"].isValid()) add("文件数量上限", fields["fileLimit"]);
        } else {
            add("文件大小（字节）", fields["bytes"]);
            add("已分配（字节）", fields["allocated"]);
            add("加密", fields["encryption"]);
            if (fields.value("maxAutoExtendMiB").toInt() > 0)
                add("自动扩展步长", fields.value("autoExtendBytes").toLongLong() == 0
                    ? QVariant("服务器默认") : QVariant(fields.value("autoExtendBytes").toString() + " 字节"));
        }
        if (profile.driver==DatabaseKind::Cloudberry) {
            try {
                const auto paths=read(db,"SELECT gp_segment_id,tblspc_loc "
                    "FROM pg_catalog.gp_tablespace_location($1::oid) ORDER BY gp_segment_id",cancel,{node.key},256);
                for (const auto& path:paths.rows)
                    add(path.value(0).toInt()==-1 ? "协调节点目录" : "分段 "+path.value(0).toString()+" 目录",path.value(1));
                if (paths.truncated || paths.cellTruncated) result.warning="分段路径过多，已截断部分结果。";
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                result.warning="无法读取分段路径。\n"+QString::fromUtf8(error.what());
            }
        }
        QueryResult files;
        try {
            files = storageFiles(db, profile, node, cancel);
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            if (!result.warning.isEmpty()) result.warning += '\n';
            result.warning += "无法读取数据文件信息。\n" + QString::fromUtf8(error.what());
        }
        int fileNumber = 0;
        QVariantList selectable;
        for (const auto& row : files.rows) {
            const auto suffix = QString::number(++fileNumber);
            add((family==Family::PostgreSql ? QString("主文件起始路径 ") : QString("数据文件 ")) + suffix,
                row.value(0));
            add((family==Family::PostgreSql ? QString("主文件总大小（字节） ") : QString("文件大小（字节） ")) + suffix,
                row.value(1));
            if (family==Family::PostgreSql)
                add("文件所属对象 " + suffix, row.value(2));
            else add("自动扩展 " + suffix, row.value(2));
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
        if (family == Family::MySql && !reserved(node, family)) {
            if (node.detail == "General" && !files.truncated && !files.cellTruncated && files.rows.size() == 1) {
                const auto path = files.rows.front().value(0).toString();
                if (!path.isEmpty()) {
                    result.sql = mysqlTablespaceCreate(identifier(node.object, profile), literal(path, family));
                    const auto encryption = fields.value("encryption").toString();
                    if (encryption == "Y" || encryption == "N")
                        result.sql += " ENCRYPTION=" + literal(encryption, family);
                    const auto autoExtend = fields.value("autoExtendBytes").toLongLong();
                    if (autoExtend > 0)
                        result.sql += " AUTOEXTEND_SIZE=" + QString::number(autoExtend);
                    result.sql += ';';
                    add("SQL 来源", "根据 InnoDB 目录重建");
                }
            } else if (node.detail == "Single") {
                const auto parts = node.object.split('/');
                if (parts.size() == 2 && !parts[0].isEmpty() && !parts[1].isEmpty() &&
                    !parts[1].contains("#P#", Qt::CaseInsensitive)) {
                    const auto table = quoteIdentifier(parts[0], profile.driver) + '.' +
                        quoteIdentifier(parts[1], profile.driver);
                    try {
                        const auto ddl = read(db, "SHOW CREATE TABLE " + table, cancel, {}, 1);
                        if (!ddl.truncated && !ddl.cellTruncated && ddl.rows.size() == 1) {
                            result.sql = ddl.rows.front().value(1).toString();
                            if (!result.sql.isEmpty()) add("SQL 来源", "所属表的原生建表定义");
                        }
                    } catch (const std::exception& error) {
                        if (cancel->load()) throw;
                        if (!result.warning.isEmpty()) result.warning += '\n';
                        result.warning += "无法读取所属表的建表定义。\n" + QString::fromUtf8(error.what());
                    }
                }
            }
        }
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}

CatalogObjectDetails readIndexTablespaceSettings(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                                                const Cancellation& cancel) {
    CatalogObjectDetails result;
    try {
        if (!tablespaceActions(profile, node).contains(Action::MoveIndex)) fail("请选择支持该操作的用户索引。");
        if (tablespaceFamily(profile.driver)==Family::PostgreSql || profile.driver==DatabaseKind::YugabyteDb) {
            const PostgresCatalogNames names(profile.driver);
            const auto indexes = read(db, "SELECT "+names.builtin("current_database")+"(),s.nspname,i.relname,"
                "i.oid::text,sp.spcname,"+names.object("get_indexdef")+"(i.oid),t.oid::text "
                "FROM "+names.object("index")+" x JOIN "+names.object("class")+" i ON i.oid=x.indexrelid "
                "JOIN "+names.object("class")+" t ON t.oid=x.indrelid JOIN "+names.object("namespace")+" s ON s.oid=t.relnamespace "
                "JOIN "+names.object("database")+" d ON d.datname="+names.builtin("current_database")+"() "
                "JOIN "+names.object("tablespace")+" sp ON sp.oid=COALESCE(NULLIF(i.reltablespace,0),d.dattablespace) "
                "WHERE " + QString(usesPostgresJdbcBindings(profile.driver)
                    ? "s.nspname=? AND t.relname=? AND i.relname=?" : "s.nspname=$1 AND t.relname=$2 AND i.relname=$3") +
                " AND i.relnamespace=t.relnamespace AND i.relkind='i' AND i.relpersistence IN ('p','u') AND x.indisvalid AND x.indisready"+
                QString(profile.driver==DatabaseKind::YugabyteDb ? " AND NOT x.indisprimary AND "
                    "NOT (SELECT is_colocated FROM pg_catalog.yb_table_properties(i.oid))" : ""),
                cancel, {node.schema,node.object,node.name}, 2);
            const auto row = indexes.rows.value(0);
            const auto database = node.database.isEmpty() ? profile.database : node.database;
            if (indexes.rows.size() != 1 || indexes.truncated || indexes.cellTruncated ||
                (!database.isEmpty() && row.value(0).toString() != database) ||
                row.value(1).toString() != node.schema || row.value(2).toString() != node.name ||
                row.value(3).toUInt() == 0 || row.value(4).toString().isEmpty() || row.value(5).toString().isEmpty())
                fail("仅支持迁移可以唯一确认的普通 PostgreSQL 索引。");
            const auto locations = read(db, "SELECT spcname FROM "+names.object("tablespace")+" WHERE LOWER(spcname)<>'"+names.prefix+"global' "
                "AND ("+names.builtin("has_tablespace_privilege")+"(oid,'CREATE') OR oid=(SELECT dattablespace "
                "FROM "+names.object("database")+" WHERE datname="+names.builtin("current_database")+"())) ORDER BY spcname",
                cancel, {}, 4096);
            if (locations.truncated || locations.cellTruncated) fail("未能完整读取可用表空间。");
            QStringList targets;
            for (const auto& space : locations.rows) targets << space.value(0).toString();
            const auto key = row.value(3).toString() + '/' + row.value(6).toString();
            const QVariantList entries{QVariantMap{{"kind",int(IndexStorageKind::Index)}, {"space",row.value(4)},
                {"identity",key}, {"definition",row.value(5)}}};
            result.settings = {{"owner",node.schema}, {"indexSegments",entries}, {"databaseTablespaces",targets}};
            return result;
        }
        if (profile.driver == DatabaseKind::Dameng) {
            const auto indexes = read(db, "SELECT i.owner,i.tablespace_name,o.object_id, "
                "SYS.DBMS_METADATA.GET_DDL('INDEX',i.index_name,i.owner) "
                "FROM SYS.ALL_INDEXES i JOIN SYS.ALL_OBJECTS o ON o.owner=i.owner AND o.object_name=i.index_name "
                "AND o.object_type='INDEX' WHERE i.table_owner=? AND i.table_name=? AND i.index_name=? "
                "AND i.generated='N' AND i.temporary='N' AND i.partitioned='NO' AND i.visibility='VISIBLE' "
                "AND i.status='VALID' AND i.index_type IN ('NORMAL','FUNCTION-BASED NORMAL') "
                "AND NOT EXISTS (SELECT 1 FROM SYS.ALL_CONSTRAINTS c "
                "WHERE c.index_owner=i.owner AND c.index_name=i.index_name)",
                cancel, {node.schema,node.object,node.name}, 2);
            if (indexes.rows.size() != 1 || indexes.truncated || indexes.cellTruncated)
                fail("仅支持迁移可完整读取、未绑定约束的普通达梦索引。");
            const auto& index = indexes.rows.front();
            const auto owner = index.value(0).toString();
            const auto space = index.value(1).toString();
            const auto identity = index.value(2).toString();
            const auto definition = index.value(3).toString();
            if (owner != node.schema || protectedSchema(profile.driver, owner) || space.isEmpty() || identity.isEmpty())
                fail("索引元数据无法核对。");
            damengIndexPlacement(definition, space, profile);
            const auto catalog = spaces(db, profile, cancel);
            if (catalog.truncated) fail("未能完整读取目标表空间列表。");
            QStringList targets;
            for (const auto& candidate : catalog.nodes)
                if ((!reserved(candidate, Family::Dameng) || candidate.object == "MAIN") &&
                    candidate.detail == "PERMANENT" && candidate.tableProperties.value("status").toString() == "ONLINE")
                    targets << candidate.object;
            const QVariantList entries{QVariantMap{{"kind",int(IndexStorageKind::Index)}, {"space",space},
                {"identity",identity}, {"definition",definition}}};
            result.settings = {{"owner",owner}, {"indexSegments",entries}, {"databaseTablespaces",targets}};
            return result;
        }
        const bool oceanBase = profile.driver == DatabaseKind::OceanBaseOracle;
        const bool yashan = profile.driver == DatabaseKind::YashanDb;
        const auto indexes = read(db, QString("SELECT i.owner,i.tablespace_name,i.partitioned,i.index_type,i.temporary,o.object_id "
            "FROM all_indexes i JOIN all_objects o ON o.owner=i.owner AND o.object_name=i.index_name "
            "AND o.object_type='INDEX' AND o.subobject_name IS NULL ") +
            (oceanBase || yashan ? "WHERE i.table_owner=? AND i.table_name=? AND i.index_name=?"
                                : "WHERE i.table_owner=:1 AND i.table_name=:2 AND i.index_name=:3") +
            (yashan ? " AND o.sharded='N' AND o.database_maintained='N'" : ""),
            cancel, {node.schema, node.object, node.name}, 2);
        if (indexes.truncated || indexes.cellTruncated || indexes.rows.size() != 1)
            fail("无法唯一识别索引，请刷新目录后重试。");
        const auto& index = indexes.rows.front();
        const auto owner = index.value(0).toString();
        const auto type = index.value(3).toString();
        if (owner.isEmpty() || protectedSchema(profile.driver, owner) || index.value(4).toString() != "N" ||
            !QStringList{"NORMAL", "NORMAL/REV", "BITMAP", "FUNCTION-BASED NORMAL", "FUNCTION-BASED BITMAP"}.contains(type))
            fail("此索引类型不支持通用表空间重建，请通过专用 SQL 管理。");
        QVariantList segments;
        const auto include = [&](IndexStorageKind kind, const QString& name, const QString& space,
                                 const QString& id, const QString& parent = {}) {
            if (id.isEmpty() || (!oceanBase && space.isEmpty())) fail("索引段的目录信息不完整。");
            segments << QVariantMap{{"kind", int(kind)}, {"name", name}, {"space", space}, {"identity", id}, {"parent", parent}};
        };
        if (!oceanBase && QStringList{"YES","Y"}.contains(index.value(2).toString())) {
            const auto partitions = read(db, "SELECT p.partition_name,p.tablespace_name,o.object_id FROM all_ind_partitions p "
                "JOIN all_objects o ON o.owner=p.index_owner AND o.object_name=p.index_name AND o.subobject_name=p.partition_name "
                "AND o.object_type='INDEX PARTITION' WHERE " +
                QString(yashan ? "p.index_owner=? AND p.index_name=? AND p.composite IN ('N','NO')" :
                    "p.index_owner=:1 AND p.index_name=:2 AND p.composite='NO'") + " ORDER BY p.partition_position", cancel, {owner, node.name}, 4096);
            const auto subpartitions = read(db, "SELECT p.subpartition_name,p.tablespace_name,o.object_id,p.partition_name "
                "FROM all_ind_subpartitions p JOIN all_objects o ON o.owner=p.index_owner AND o.object_name=p.index_name "
                "AND o.subobject_name=p.subpartition_name AND o.object_type='INDEX SUBPARTITION' "
                "WHERE " + QString(yashan ? "p.index_owner=? AND p.index_name=?" : "p.index_owner=:1 AND p.index_name=:2") +
                " ORDER BY p.partition_name,p.subpartition_position",
                cancel, {owner, node.name}, 4096);
            if (partitions.truncated || partitions.cellTruncated || subpartitions.truncated || subpartitions.cellTruncated)
                fail("索引分区超过完整读取上限。");
            for (const auto& row : partitions.rows)
                include(IndexStorageKind::Partition, row.value(0).toString(), row.value(1).toString(), row.value(2).toString());
            for (const auto& row : subpartitions.rows)
                include(IndexStorageKind::Subpartition, row.value(0).toString(), row.value(1).toString(),
                        row.value(2).toString(), row.value(3).toString());
        } else {
            include(IndexStorageKind::Index, {}, index.value(1).toString(), index.value(5).toString());
        }
        const auto storage = spaces(db, profile, cancel);
        if (storage.truncated) fail("未能完整读取目标表空间列表。");
        QStringList targets;
        const auto family = tablespaceFamily(profile.driver);
        for (const auto& candidate : storage.nodes)
            if ((!reserved(candidate, family) || (yashan && candidate.object == "USERS")) && (oceanBase ||
                (candidate.detail == "PERMANENT" && candidate.tableProperties.value("status").toString() == "ONLINE")))
                targets << candidate.object;
        result.settings = {{"owner", owner}, {"indexSegments", segments}, {"databaseTablespaces", targets}};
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
        const bool postgresIndex = request.action == Action::MoveIndex && tablespaceFamily(profile.driver)==Family::PostgreSql;
        auto target = moveDatabase ? databaseTablespaceAdmin(profile, node) : profile;
        // All tablespace DDL runs on an isolated connection in autocommit mode.
        target.advanced.initialSql.clear();
        if (request.action==Action::MoveIndex && !node.database.isEmpty() &&
            (postgresIndex || profile.driver==DatabaseKind::YugabyteDb)) target.database = node.database;
        if (target.driver==DatabaseKind::GBase8a) target.database=node.database;
        const auto db = connectDatabase(target);
        if (target.driver == DatabaseKind::OceanBase && !moveDatabase &&
            oceanBaseCommunityTablespaceDdlUnavailable(*db, cancel))
            fail("OceanBase 社区版没有开放此表空间 DDL。当前连接仍可查看服务器提供的表空间目录。");
        if (target.driver==DatabaseKind::GBase8a) {
            auto current=node;
            if (moveDatabase) {
                const auto details=readDatabaseTablespaceSettings(*db,target,node,cancel);
                if (!details.error.isEmpty() || details.cancelled) fail(details.error);
                if (details.settings.value("databaseDefault").toString()!=request.expectedDefault ||
                    !details.settings.value("databaseTablespaces").toStringList().contains(request.name))
                    fail("默认表空间或目标已变化，请重新读取。");
            } else if (node.kind=="tablespace") current=currentSpace(*db,target,node,cancel);
            const auto response=read(*db,tablespaceSql(target,current,request),cancel);
            result.applied=!response.cancelled;
            result.cancelled=response.cancelled;
            return result;
        }
        if ((hasGaussDatabaseNode(target.driver) || usesPostgresDatabaseCatalogJdbc(target.driver)) && (moveDatabase || postgresIndex))
            requirePostgresJdbcDatabase(*db,moveDatabase ? target.database : node.database,cancel,target.driver);
        const auto indexTransaction=[&](TransactionAction action,const Cancellation& token) {
            if (hasGaussDatabaseNode(target.driver)) return gaussTransaction(*db,action,token);
            read(*db,action==TransactionAction::Begin ? "BEGIN" :
                action==TransactionAction::Commit ? "COMMIT" : "ROLLBACK",token);
        };
        if (target.driver==DatabaseKind::PolarDbPostgres && request.action==Action::Create) {
            const auto privilege=read(*db,"SELECT rolsuper FROM pg_catalog.pg_roles WHERE rolname=current_user",cancel,{},1);
            if (!privilege.rows.value(0).value(0).toBool()) fail("新建表空间需要支持自管目录的 PolarDB 部署和超级用户权限。");
        }
        bool movingIndex = false;
        const auto rollback = qScopeGuard([&] {
            if (movingIndex) {
                try { indexTransaction(TransactionAction::Rollback,cancellation()); }
                catch (...) {}
            }
        });
        if (postgresIndex) {
            movingIndex = true;
            indexTransaction(TransactionAction::Begin,cancel);
            read(*db,usesGaussCatalog(profile.driver) ? "SET LOCAL lockwait_timeout = 5000" :
            "SET LOCAL lock_timeout = '5s'",cancel);
            read(*db,"LOCK TABLE " + identifier(node.schema,profile) + '.' + identifier(node.object,profile) +
                " IN SHARE ROW EXCLUSIVE MODE",cancel);
        }
        const bool moveIndex = request.action == Action::MoveIndex;
        const bool byName = target.driver == DatabaseKind::OceanBase && node.kind == "tablespaces";
        const auto actionTarget = moveDatabase || moveIndex || byName || request.action == Action::Create
            ? node : currentSpace(*db, target, node, cancel);
        if (request.action == Action::ConfigureDb2Growth &&
            actionTarget.tableProperties.value("db2Growth") != node.tableProperties.value("db2Growth"))
            fail("表空间增长设置或成员已变化，请刷新目录后重试。");
        if (request.action == Action::SetDb2Prefetch &&
            actionTarget.tableProperties.value("db2Prefetch") != node.tableProperties.value("db2Prefetch"))
            fail("表空间预取设置已变化，请刷新目录后重试。");
        const auto sql = tablespaceSql(target, actionTarget, request);
        if (moveIndex) {
            const auto details = readIndexTablespaceSettings(*db, target, node, cancel);
            if (details.cancelled) fail("操作已停止");
            if (!details.error.isEmpty()) fail(details.error);
            const auto segments = details.settings.value("indexSegments").toList();
            const auto matches = [&](const QVariant& value) {
                const auto entry = value.toMap();
                return entry.value("kind").toInt() == int(request.indexStorageKind) &&
                    entry.value("name").toString() == request.indexSegment &&
                    entry.value("space").toString() == request.expectedIndexTablespace &&
                    entry.value("identity").toString() == request.indexIdentity &&
                    entry.value("definition").toString() == request.indexDefinition;
            };
            if (details.settings.value("owner").toString() != request.indexOwner ||
                !std::any_of(segments.cbegin(), segments.cend(), matches) ||
                !details.settings.value("databaseTablespaces").toStringList().contains(request.name))
                fail("索引段或目标表空间已变化，请重新选择。");
        }
        if (moveDatabase && target.driver == DatabaseKind::OceanBase) {
            const auto details = readDatabaseTablespaceSettings(*db,target,node,cancel);
            if (details.cancelled) fail("操作已停止");
            if (!details.error.isEmpty()) fail(details.error);
            if (details.settings.value("databaseIdentity").toString() != request.expectedDatabase ||
                details.settings.value("databaseDefault").toString() != request.expectedDefault)
                fail("数据库默认表空间已变化，请重新打开设置。");
        } else if (moveDatabase) {
            const auto current = target.driver==DatabaseKind::YugabyteDb ? yugabyteDatabaseStorage(*db,node,cancel) :
                postgresDatabaseStorage(*db,node,cancel,target.driver);
            if (current.value("databaseIdentity").toString() != request.expectedDatabase ||
                current.value("databaseDefault").toString() != request.expectedDefault)
                fail("数据库或默认表空间已变化，请重新读取后再迁移。");
            if (!postgresDatabaseStorageTargets(*db, cancel,target.driver).contains(request.name))
                fail("目标表空间不可用，请重新选择。");
        } else if (request.action == Action::SetDatabaseDefault || request.action == Action::SetDatabaseTemporaryDefault) {
            const auto current = oracleDefaultTablespace(*db, request.action == Action::SetDatabaseTemporaryDefault, cancel);
            if (current.first != request.expectedDefault || (!request.expectedDatabase.isEmpty() && current.second != request.expectedDatabase))
                fail("当前容器或默认表空间已变化，请重新打开设置核对。");
        }
        if (request.action==Action::SetReplicaPlacement || request.action==Action::SetReadReplicaPlacement) {
            for (auto key:{"replicaPlacement","readReplicaPlacement"})
                if (actionTarget.tableProperties.value(key)!=node.tableProperties.value(key))
                    fail("副本放置已变化，请刷新目录后再修改。");
        }
        if (request.action == Action::SetLogging || request.action == Action::SetForceLogging) {
            const auto field = request.action == Action::SetLogging ? "logging" : "forceLogging";
            const auto current = actionTarget.tableProperties.value(field).toString();
            const auto enabled = request.action == Action::SetLogging ? "LOGGING" : "YES";
            if (current.isEmpty() || current != node.tableProperties.value(field).toString())
                fail("日志设置已变化，请刷新表空间目录后重试。");
            if ((current == enabled) == request.enableSetting) fail("此日志设置已经生效。");
        }
        if (request.action == Action::SetFileLimit &&
            actionTarget.tableProperties.value("fileLimit") != node.tableProperties.value("fileLimit"))
            fail("表空间文件数量上限已变化，请刷新目录后重试。");
        if (request.action==Action::SetPlannerCost && actionTarget.tableProperties.value("options")!=node.tableProperties.value("options"))
            fail("规划参数已变化，请刷新表空间目录后重试。");
        if (request.action == Action::ResizeMaxSize &&
            (actionTarget.tableProperties.value("maxSize") != node.tableProperties.value("maxSize") ||
             actionTarget.tableProperties.value("quotaSchema") != node.tableProperties.value("quotaSchema")))
            fail("表空间容量上限已变化，请刷新目录后重试。");
        if (target.driver==DatabaseKind::Kingbase &&
            (request.action==Action::Online || request.action==Action::Offline ||
             request.action==Action::ReadOnly || request.action==Action::ReadWrite) &&
            (actionTarget.tableProperties.value("status")!=node.tableProperties.value("status") ||
             actionTarget.tableProperties.value("readOnly")!=node.tableProperties.value("readOnly")))
            fail("表空间状态已变化，请刷新目录后重试。");
        if (request.action == Action::SetAutoExtendSize &&
            actionTarget.tableProperties.value("autoExtendBytes") != node.tableProperties.value("autoExtendBytes"))
            fail("自动扩展步长已变化，请刷新目录后重试。");
        if (request.action == Action::ConfigureFileGrowth || request.action == Action::ResizeFile ||
            request.action == Action::RenameFile || request.action == Action::DropFile) {
            const auto files = storageFiles(*db, target, actionTarget, cancel);
            const auto file = std::find_if(files.rows.cbegin(), files.rows.cend(), [&](const auto& entry) {
                return entry.value(0).toString() == request.location && growthSnapshotKey(entry) == request.fileIdentity;
            });
            if (files.truncated || files.cellTruncated || file == files.rows.cend())
                fail("数据文件已变化，请刷新后重新选择");
            if (request.action == Action::DropFile && files.rows.size() <= 1)
                fail("表空间必须至少保留一个文件。");
            if (request.action == Action::ConfigureFileGrowth && request.autoExtend &&
                qint64(request.growthLimitMiB) * 1024 * 1024 < file->value(1).toLongLong())
                fail("扩展上限不能小于数据文件的当前大小");
        }
        const auto outcome = db->executeDefinition(sql, {}, cancel);
        result.cancelled = outcome.cancelled || cancel->load();
        result.error = outcome.error;
        if (target.driver == DatabaseKind::OceanBase && request.action == Action::Create &&
            result.error.contains("not supported", Qt::CaseInsensitive))
            result.error += "\n当前 OceanBase MySQL 租户未开放 CREATE TABLESPACE。请核对部署版本、版本许可和该租户的表空间能力。";
        result.applied = !outcome.cancelled && outcome.error.isEmpty();
        if (moveDatabase && (target.driver==DatabaseKind::PolarDbPostgres || target.driver==DatabaseKind::HighGo || usesGaussWireCatalog(target.driver) ||
            usesPostgresCoordinator(target.driver)) && result.applied) {
            const auto verified=postgresDatabaseStorage(*db,node,cancel);
            if (verified.value("databaseIdentity").toString()!=request.expectedDatabase ||
                verified.value("databaseDefault").toString()!=request.name)
                fail("服务器未采用指定表空间。请确认部署支持自定义表空间。");
        }
        if (moveDatabase && usesPostgresJdbcBindings(target.driver) && result.applied) {
            const auto verified=postgresDatabaseStorage(*db,node,cancel,target.driver);
            if (verified.value("databaseIdentity").toString()!=request.expectedDatabase ||
                verified.value("databaseDefault").toString()!=request.name)
                fail("服务器未采用指定的数据库默认表空间。");
        }
        if (postgresIndex && result.applied) {
            result.applied = false;
            const auto after = readIndexTablespaceSettings(*db,target,node,cancel);
            const auto entries = after.settings.value("indexSegments").toList();
            if (!after.error.isEmpty() || entries.size() != 1 ||
                entries.front().toMap().value("identity").toString() != request.indexIdentity ||
                entries.front().toMap().value("space").toString() != request.name)
                fail("索引迁移后无法复核对象和表空间，已撤销本次操作。");
            indexTransaction(TransactionAction::Commit,cancel);
            movingIndex = false;
            result.applied = true;
        } else if (moveIndex && profile.driver==DatabaseKind::YugabyteDb && result.applied) {
            const auto after=readIndexTablespaceSettings(*db,target,node,cancel);
            const auto entries=after.settings.value("indexSegments").toList();
            if (!after.error.isEmpty() || entries.size()!=1 ||
                entries.front().toMap().value("identity").toString()!=request.indexIdentity ||
                entries.front().toMap().value("space").toString()!=request.name)
                result.diagnostics="已提交索引迁移，目录尚待核对。";
            else result.diagnostics="已修改索引放置。底层副本由 YugabyteDB 在后台迁移。";
        }
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}

bool supportsDb2TableMove(DatabaseKind kind, const CatalogNode& node) {
    return kind == DatabaseKind::Db2 && node.kind == "table" && !node.schema.isEmpty() &&
        !node.object.isEmpty() && !protectedSchema(kind, node.schema);
}

namespace {
constexpr auto db2MoveCall = "CALL SYSPROC.ADMIN_MOVE_TABLE(?, ?, ?, ?, ?, '', '', '', '', ?, 'MOVE')";

struct Db2TableStorage {
    Db2TablePlacement placement;
    QString unavailable;
};

Db2TableStorage db2TableStorage(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto table = read(db,
        "SELECT TABLEID,TBSPACEID,CHAR(CREATE_TIME),CHAR(ALTER_TIME),TBSPACE,INDEX_TBSPACE,LONG_TBSPACE,"
        "TYPE,TABLEORG,STATUS,OWNERTYPE,DATACAPTURE FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=?",
        cancel, {node.schema, node.object}, 2);
    if (table.truncated || table.cellTruncated || table.rows.size() != 1)
        fail("未能确认表的目录记录，请刷新后重试。");
    const auto& row = table.rows.front();
    Db2TableStorage result;
    if (row.value(7).toString() != "T" || row.value(8).toString() != "R" ||
        row.value(9).toString() != "N" || row.value(10).toString() == "S" ||
        row.value(11).toString() == "Y" || row.value(4).toString().isEmpty() ||
        row.value(0).isNull() || row.value(1).isNull() || row.value(2).isNull()) {
        result.unavailable = "目前可迁移正常状态下未启用数据捕获的非分区行组织用户表。";
        return result;
    }
    auto& placement = result.placement;
    placement.identity = row[0].toString() + '/' + row[1].toString() + '/' +
        row[2].toString() + '/' + row[3].toString();
    placement.data = row[4].toString();
    placement.indexes = row[5].isNull() ? placement.data : row[5].toString();
    placement.longData = row[6].isNull() ? placement.data : row[6].toString();
    return result;
}

QVariantMap db2MoveProtocol(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto exists = read(db,
        "SELECT 1 FROM SYSCAT.TABLES WHERE TABSCHEMA='SYSTOOLS' AND TABNAME='ADMIN_MOVE_TABLE'", cancel);
    if (exists.rows.isEmpty()) return {};
    const auto rows = read(db, "SELECT KEY,VALUE FROM SYSTOOLS.ADMIN_MOVE_TABLE WHERE TABSCHEMA=? AND TABNAME=? "
        "AND KEY IN ('STATUS','ORIGINAL')", cancel, {node.schema, node.object}, 3);
    if (rows.truncated || rows.cellTruncated) fail("无法完整读取 Db2 迁移状态。");
    QVariantMap protocol;
    for (const auto& row : rows.rows)
        protocol.insert(row.value(0).toString().trimmed(), row.value(1).toString().trimmed());
    return protocol;
}

bool db2MoveInProgress(const QString& status) {
    return !status.isEmpty() && status != "COMPLETE" && status != "COMPLETED" && status != "CANCELLED";
}

QString db2MovePriorBackup(Database& db, const CatalogNode& node, const QVariantMap& protocol, const Cancellation& cancel) {
    const auto original = protocol.value("ORIGINAL").toString();
    if (original.isEmpty() || db2MoveInProgress(protocol.value("STATUS").toString())) return {};
    const auto exists = read(db, "SELECT 1 FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=?",
        cancel, {node.schema, original}, 2);
    if (exists.rows.isEmpty()) return {};
    return "Db2 会重复使用迁移副本及索引名称。再次迁移前，请先归档保留的原表及其索引 " +
        quoteIdentifier(node.schema, DatabaseKind::Db2) + "." + quoteIdentifier(original, DatabaseKind::Db2) + "。";
}

ConnectionProfile db2MoveProfile(const ConnectionProfile& profile, const CatalogNode& node) {
    if (!supportsDb2TableMove(profile.driver, node) || profile.http.enabled)
        fail("此对象无法使用 Db2 表空间迁移。");
    auto target = profile;
    if (!node.database.isEmpty()) {
        if (!profile.database.isEmpty() && profile.database != node.database)
            fail("连接数据库与此表不一致。");
        target.database = node.database;
    }
    target.advanced.initialSql.clear();
    return target;
}

QVector<CatalogNode> db2MoveDestinations(Database& db, const Cancellation& cancel) {
    const auto rows = read(db, "SELECT TBSPACE,TBSPACEID,CHAR(CREATE_TIME),DATATYPE "
        "FROM SYSCAT.TABLESPACES WHERE DATATYPE IN ('A','L') ORDER BY TBSPACE", cancel);
    if (rows.truncated || rows.cellTruncated) fail("无法完整读取可用的表空间。");
    QVector<CatalogNode> destinations;
    for (const auto& row : rows.rows) {
        const auto name = row.value(0).toString();
        if (name.startsWith("SYS", Qt::CaseInsensitive)) continue;
        const auto identity = row.value(1).toString() + '/' + row.value(2).toString();
        const QString type = row.value(3).toString() == "L" ? "大型" : "常规";
        destinations << item(name, identity, type, {});
    }
    return destinations;
}

QStringList db2MoveParameters(const ConnectionProfile& profile, const CatalogNode& node, const Db2TableMoveRequest& request) {
    db2MoveProfile(profile, node);
    if (profile.readOnly) fail("此连接为只读连接。");
    if (request.expected.identity.isEmpty() || request.data.object.isEmpty() || request.indexes.object.isEmpty() ||
        request.longData.object.isEmpty() || request.data.key.isEmpty() || request.indexes.key.isEmpty() ||
        request.longData.key.isEmpty())
        fail("请读取当前表并选择全部目标表空间。");
    if (request.data.object == request.expected.data && request.indexes.object == request.expected.indexes &&
        request.longData.object == request.expected.longData)
        fail("请至少选择一个不同的表空间。");
    return {node.schema, node.object, request.data.object, request.indexes.object, request.longData.object,
            request.keepOriginal ? QString("KEEP") : QString{}};
}
}

Db2TableMoveState readDb2TableMove(const ConnectionProfile& profile, const CatalogNode& node, const Cancellation& cancel) {
    Db2TableMoveState state;
    try {
        auto db = connectDatabase(db2MoveProfile(profile, node));
        const auto table = db2TableStorage(*db, node, cancel);
        state.placement = table.placement;
        state.unavailable = table.unavailable;
        const auto protocol = db2MoveProtocol(*db, node, cancel);
        state.status = protocol.value("STATUS").toString();
        state.original = protocol.value("ORIGINAL").toString();
        if (state.unavailable.isEmpty()) state.unavailable = db2MovePriorBackup(*db, node, protocol, cancel);
        if (state.unavailable.isEmpty() && !db2MoveInProgress(state.status))
            state.destinations = db2MoveDestinations(*db, cancel);
    } catch (const std::exception& error) {
        state.error = QString::fromUtf8(error.what());
    }
    return state;
}

QString db2TableMoveSql(const ConnectionProfile& profile, const CatalogNode& node, const Db2TableMoveRequest& request) {
    auto args = db2MoveParameters(profile, node, request);
    for (auto& arg : args) arg = literal(arg, Family::Db2);
    return "CALL SYSPROC.ADMIN_MOVE_TABLE(\n    " + args.mid(0, 2).join(", ") + ",\n    " +
        args.mid(2, 3).join(", ") + ",\n    '', '', '', '', " + args.last() + ", 'MOVE'\n);";
}

Db2TableMoveResult moveDb2Table(const ConnectionProfile& profile, const CatalogNode& node,
                                 const Db2TableMoveRequest& request, const Cancellation& cancel) {
    Db2TableMoveResult result;
    try {
        const auto args = db2MoveParameters(profile, node, request);
        const auto target = db2MoveProfile(profile, node);
        auto db = connectDatabase(target);
        const auto table = db2TableStorage(*db, node, cancel);
        if (!table.unavailable.isEmpty()) fail(table.unavailable);
        if (!(table.placement == request.expected))
            fail("表或其存储位置已变化，请重新读取后再迁移。");
        const auto protocol = db2MoveProtocol(*db, node, cancel);
        if (db2MoveInProgress(protocol.value("STATUS").toString()))
            fail("Db2 已记录进行中或待清理的迁移，请先检查迁移状态。");
        const auto backup = db2MovePriorBackup(*db, node, protocol, cancel);
        if (!backup.isEmpty()) fail(backup);
        const auto destinations = db2MoveDestinations(*db, cancel);
        for (const auto& selected : {request.data, request.indexes, request.longData}) {
            if (std::none_of(destinations.cbegin(), destinations.cend(), [&](const CatalogNode& current) {
                return current.object == selected.object && current.key == selected.key;
            })) fail("目标表空间已变化，请重新读取后选择。");
        }

        QVector<QVariant> bindings;
        for (const auto& value : args) bindings << value;
        if (cancel->load()) fail("操作已停止");
        result.submitted = true;
        read(*db, db2MoveCall, cancel, bindings);
        const auto after = db2TableStorage(*db, node, cancel).placement;
        const auto completed = db2MoveProtocol(*db, node, cancel);
        if (after.identity.isEmpty() || after.identity == table.placement.identity || after.data != request.data.object ||
            after.indexes != request.indexes.object || after.longData != request.longData.object ||
            db2MoveInProgress(completed.value("STATUS").toString()))
            fail("Db2 返回后尚未确认所有目标位置，请查看迁移状态和目录。");
        if (request.keepOriginal) {
            result.original = completed.value("ORIGINAL").toString();
            if (result.original.isEmpty() || result.original == node.object)
                fail("已确认新表空间，但未能确认保留的原表名称。");
            const auto original = read(*db,
                "SELECT TABLEID,TBSPACEID,CHAR(CREATE_TIME) FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=?",
                cancel, {node.schema, result.original}, 2);
            if (original.rows.size() != 1)
                fail("已确认新表空间，但未能在目录中找到保留的原表。");
            const auto& row = original.rows.front();
            const auto originalPrefix = row.value(0).toString() + '/' + row.value(1).toString() + '/' + row.value(2).toString() + '/';
            if (!table.placement.identity.startsWith(originalPrefix))
                fail("已确认新表空间，但原表副本的目录标识需进一步核对。");
        }
        result.applied = true;
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
        if (result.submitted) {
            if (result.error.contains("42710"))
                result.error += "\nDb2 报告对象名称冲突，请核对以前保留的原表及其索引。";
            result.error += "\n请重新读取迁移状态并核对表空间，再决定如何处理。";
        }
    }
    return result;
}
}
