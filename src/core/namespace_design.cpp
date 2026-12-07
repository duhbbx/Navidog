#include "navidog/intersystems.hpp"
#include "navidog/analytical_jdbc.hpp"
#include "ignite3_objects.hpp"
#include "navidog/olap_workbench.hpp"
#include "navidog/spanner.hpp"
#include "navidog/neo4j.hpp"
#include "navidog/bigquery.hpp"
#include "navidog/kyuubi_backend.hpp"
#include "navidog/spark_catalog.hpp"
#include "navidog/impala_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "navidog/namespace_design.hpp"
#include "navidog/tdengine.hpp"
#include "navidog/iotdb.hpp"
#include "navidog/cnosdb.hpp"
#include "navidog/sqlserver_dependency_drop.hpp"
#include "navidog/database.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/document_commands.hpp"
#include "navidog/object_management.hpp"
#include "navidog/snowflake_catalog.hpp"
#include "navidog/databricks_catalog.hpp"
#include "jdbc_catalog.hpp"
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <sqlite3.h>

namespace navidog {
#ifdef NAVIDOG_HAS_FIREBIRD
NamespaceResult changeFirebirdDatabase(const ConnectionProfile&, const QString&, bool, const Cancellation&);
#endif

namespace {
void require(bool condition,const QString& message) { if(!condition)throw std::runtime_error(message.toStdString()); }
void identifier(const QString& name,DatabaseKind kind) {
    require(!name.trimmed().isEmpty() && !name.contains(QChar(0)),"请填写有效名称。");
    const bool pgNames = usesNativePostgres(kind) || usesPostgresDatabaseCatalogJdbc(kind);
    const bool bytes = pgNames || kind == DatabaseKind::Db2 || kind == DatabaseKind::Dameng;
    const int max = pgNames ? 63 : isH2Family(kind) ? 256 : (kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql) ? 255
        : kind == DatabaseKind::SQLServer || bytes ? 128 : 64;
    require((bytes ? name.toUtf8().size() : name.size()) <= max,
        QString("名称过长；此数据库允许最多 %1 %2。").arg(max).arg(bytes ? "字节" : "字符"));
}
QString option(const QString& value) {
    require(QRegularExpression("^[A-Za-z0-9_]+$").match(value).hasMatch(),"字符集或排序规则名称无效。");return value;
}
QString oracleUserSql(DatabaseKind kind, const NamespaceDraft& d, bool revealPassword) {
    const bool oceanBase = kind == DatabaseKind::OceanBaseOracle;
    // Use the legacy identifier bound so the same dialog also works with 11g.
    for(const auto& name:{d.name,d.defaultTablespace,d.temporaryTablespace})if(!name.isEmpty()) {
        const int limit = oceanBase ? 64 : 30;
        require(!name.trimmed().isEmpty() && name.toUtf8().size() <= limit && !name.contains(QChar(0)) &&
            !name.contains('"'), QString("用户或表空间名称须为 1–%1 字节，不能包含双引号。").arg(limit));
        for(auto c:name)require(!c.isSpace() || c==QChar(' '),"Oracle 名称不能包含换行或控制字符。");
        for(auto c:name)require(c.unicode()>=32 && c.unicode()!=127,"Oracle 名称不能包含控制字符。");
    }
    require(!d.name.isEmpty(),"请填写 Oracle 用户 / Schema 名称。");
    require(!d.name.startsWith("C##",Qt::CaseInsensitive),"此窗口创建本地用户，请连接目标 PDB，并使用不以 C## 开头的名称。");
    require(!d.password.isEmpty() && d.password.toUtf8().size()<=30,"Oracle 密码须为 1–30 字节。");
    for(auto c:d.password)require(c.unicode()>=32 && c.unicode()!=127 && c!=QChar('"') && c!=QChar(0x2028) && c!=QChar(0x2029),"Oracle 密码不能包含双引号、换行或控制字符。");
    require(d.quotaMiB>=0 && d.quotaMiB<=1048576,"配额须为 0–1048576 MiB。");
    require(d.quotaMiB==0 || !d.defaultTablespace.isEmpty(),"设置配额前请指定默认表空间。");
    if (oceanBase) {
        require(d.temporaryTablespace.isEmpty() && d.quotaMiB == 0,
            "OceanBase Oracle 用户可设置默认逻辑表空间。");
        require(!d.accountLocked, "OceanBase 创建账户后可使用 ALTER USER 锁定。");
    }
    auto q=[kind](const QString& name){return quoteIdentifier(name,kind);};
    QString sql="CREATE USER "+q(d.name)+" IDENTIFIED BY \""+(revealPassword?d.password:QString("<password>"))+"\"";
    if(!d.defaultTablespace.isEmpty())sql+=" DEFAULT TABLESPACE "+q(d.defaultTablespace);
    if(!d.temporaryTablespace.isEmpty())sql+=" TEMPORARY TABLESPACE "+q(d.temporaryTablespace);
    if(d.quotaMiB>0)sql+=" QUOTA "+QString::number(d.quotaMiB)+"M ON "+q(d.defaultTablespace);
    if (!oceanBase) sql += d.accountLocked ? " ACCOUNT LOCK" : " ACCOUNT UNLOCK";
    return sql;
}
QString cqlString(QString value) {
    require(!value.contains(QChar(0)), "数据中心名称不能包含空字符。");
    return "'" + value.replace("'", "''") + "'";
}
void userKeyspace(const QString& name) {
    require(QRegularExpression("^[A-Za-z0-9_]{1,48}$").match(name).hasMatch(),
        "键空间名称须为 1–48 个英文字母、数字或下划线。");
    require(!isSystemKeyspace(name), "此入口只操作用户键空间。");
}
void userMongoDatabase(const QString& name) {
    require(!name.isEmpty() && name.toUtf8().size() < 64, "数据库名称须为 1–63 个 UTF-8 字节。");
    require(!isSystemMongoDatabase(name), "此入口只操作用户数据库。");
    for (const auto ch : name)
        require(ch.unicode() >= 32 && !ch.isSpace() && !QString("/\\.\"$").contains(ch), "MongoDB 数据库名称包含无效字符。");
}
QString mongoCreateDatabaseCommand(const NamespaceDraft& draft) {
    userMongoDatabase(draft.name);
    const auto& collection = draft.firstCollection;
    require(!collection.trimmed().isEmpty() && !collection.contains(QChar(0)) && !collection.contains('$') &&
        !collection.startsWith("system."), "请填写有效的首个集合名称。");
    require(draft.name.toUtf8().size() + 1 + collection.toUtf8().size() <= 255, "数据库名和集合名合计过长。");
    return mongoCommandDraft("create", collection);
}
QString keyspaceSql(const ConnectionProfile& profile, const NamespaceDraft& draft) {
    userKeyspace(draft.name);
    const auto quoted = quoteIdentifier(draft.name, profile.driver);
    const bool editing = draft.keyspaceBaseline.has_value();
    const auto previous = editing ? editableKeyspaceReplication(*draft.keyspaceBaseline) : std::nullopt;
    const auto input = draft.keyspaceReplication.trimmed();
    QStringList clauses;
    if (!editing || (previous && input != *previous)) {
        QStringList values{"'class': 'NetworkTopologyStrategy'"};
        QMap<QString, int> replicas;
        bool hasReplicas = false;
        for (const auto& line : input.split('\n', Qt::SkipEmptyParts)) {
            const auto split = line.lastIndexOf('=');
            const auto dc = split < 0 ? QString{} : line.left(split).trimmed();
            bool ok = false;
            const auto count = line.mid(split + 1).trimmed().toInt(&ok);
            require(!dc.isEmpty() && dc.size() <= 128 && dc != "class" && dc != "replication_factor" &&
                ok && count >= 0 && !replicas.contains(dc), "每行填写一个数据中心和副本数，如 datacenter1=3。");
            replicas.insert(dc, count);
            hasReplicas = hasReplicas || count > 0;
        }
        require(hasReplicas, "请为至少一个数据中心设置正数副本。");
        if (previous) {
            for (const auto& key : draft.keyspaceBaseline->replication.keys())
                require(key == "class" || replicas.contains(key),
                    "请保留已有数据中心。需要停用时，将对应副本数设为 0。");
        }
        for (auto entry = replicas.cbegin(); entry != replicas.cend(); ++entry)
            values << cqlString(entry.key()) + ": " + QString::number(entry.value());
        clauses << "replication = {" + values.join(", ") + "}";
    } else if (!previous) {
        require(input.isEmpty(), "此键空间的复制策略需要通过 CQL 修改。");
    }
    if (!editing || draft.keyspaceDurableWrites != draft.keyspaceBaseline->durableWrites)
        clauses << (draft.keyspaceDurableWrites ? "durable_writes = true" : "durable_writes = false");
    require(!clauses.isEmpty(), "键空间设置未修改。");
    return (editing ? "ALTER KEYSPACE " : "CREATE KEYSPACE ") + quoted + " WITH " + clauses.join(" AND ") + ";";
}
}
bool isSystemKeyspace(const QString& name) {
    const auto folded = name.toCaseFolded();
    return folded == "system" || folded.startsWith("system_");
}
KeyspaceSettings readKeyspaceSettings(Database& db, const QString& name, const Cancellation& cancel) {
    const auto result = db.executeBound(
        "SELECT JSON replication, durable_writes FROM system_schema.keyspaces WHERE keyspace_name = ?",
        {name}, {1, 65536, 65536}, cancel);
    require(!cancel->load() && !result.cancelled, "读取键空间已停止。");
    require(result.error.isEmpty(), result.error);
    require(!result.truncated && !result.cellTruncated && result.rows.size() == 1, "无法完整读取键空间设置。");
    const auto json = QJsonDocument::fromJson(result.rows.front().value(0).toString().toUtf8()).object();
    require(json.value("replication").isObject() && json.value("durable_writes").isBool(), "键空间属性格式无效。");
    return {json.value("replication").toObject(), json.value("durable_writes").toBool()};
}
std::optional<QString> editableKeyspaceReplication(const KeyspaceSettings& settings) {
    if (settings.replication.value("class").toString().section('.', -1) != "NetworkTopologyStrategy")
        return std::nullopt;
    QStringList entries;
    for (auto it = settings.replication.constBegin(); it != settings.replication.constEnd(); ++it) {
        if (it.key() == "class") continue;
        bool ok = false;
        const auto replicas = it.value().toVariant().toString().toInt(&ok);
        if (!ok || replicas < 0 || it.key().isEmpty() || it.key() != it.key().trimmed() ||
            it.key().contains('\n') || it.key().contains('\r') || it.key() == "replication_factor")
            return std::nullopt;
        entries << it.key() + "=" + QString::number(replicas);
    }
    if (entries.isEmpty()) return std::nullopt;
    return entries.join('\n');
}
bool protectedSchema(DatabaseKind kind, const QString& name) {
    const auto upper = name.toUpper();
    if (kind==DatabaseKind::Ignite3)
        return QStringList{"SYSTEM","DEFINITION_SCHEMA","INFORMATION_SCHEMA"}.contains(name);
    if (isCqlFamily(kind)) return isSystemKeyspace(name);
    if (kind == DatabaseKind::Db2) return upper.startsWith("SYS") || upper == "NULLID" || upper == "SQLJ";
    if (kind==DatabaseKind::Doltgres) return upper.startsWith("PG_") || upper=="INFORMATION_SCHEMA" || upper=="DOLT";
    if (kind==DatabaseKind::Derby)
        return upper=="APP" || upper.startsWith("SYS") || QStringList{"SQLJ","NULLID","SESSION"}.contains(upper);
    if (kind==DatabaseKind::HsqlDb) {
        CatalogNode node;
        node.kind="schema";
        node.schema=name;
        return upper=="PUBLIC" || isSystemCatalogNode(kind,node);
    }
    if (isH2Family(kind)) return upper == "INFORMATION_SCHEMA" || upper == "PUBLIC";
    if (kind == DatabaseKind::DuckDb)
        return upper == "MAIN" || upper == "INFORMATION_SCHEMA" || upper == "PG_CATALOG";
    if (kind == DatabaseKind::YashanDb)
        return QStringList{"SYS", "SYSSSO", "SYSAUDITOR", "PUBLIC"}.contains(upper);
    if (kind == DatabaseKind::Dameng)
        return QStringList{"SYS", "SYSDBA", "SYSSSO", "SYSAUDITOR", "SYSDBO", "CTISYS", "SYSGEO", "SYSJOB", "SYSBM", "SYSMAIL"}.contains(upper);
    return false;
}
static QString firebirdDatabaseLocation(const QString& input) {
    const auto address = input.trimmed();
    static const QRegularExpression drive(R"(^[A-Za-z]:[/\\])");
    static const QRegularExpression alias(R"(^[A-Za-z0-9_][A-Za-z0-9_.-]*$)");
    const auto basename = address.section(QRegularExpression("[/\\\\]"), -1).toLower();
    const bool valid = address.startsWith('/') || drive.match(address).hasMatch() || alias.match(address).hasMatch();
    require(valid && address.toUtf8().size() <= 1024 && !address.contains("://") &&
        std::none_of(address.cbegin(),address.cend(),[](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; }),
        "请输入 Firebird 服务器上的数据库完整路径或别名。");
    static const QRegularExpression securityDatabase(R"(^security[0-9]*\.(fdb|db)$)");
    require(!securityDatabase.match(basename).hasMatch(), "此入口不能管理 Firebird 安全数据库。");
    return address;
}

static QString firebirdDatabaseCharset(QString input) {
    input = input.trimmed().toUpper();
    if (input.isEmpty()) return "UTF8";
    static const QRegularExpression charset(R"(^[A-Z][A-Z0-9_]{0,30}$)");
    require(charset.match(input).hasMatch(), "请输入有效的 Firebird 字符集。");
    return input;
}

static QString qualifiedTrinoSchema(const ConnectionProfile& profile, const QString& name) {
    CatalogNode target;
    target.kind = "schema";
    target.database = profile.database;
    target.schema = name;
    require(!target.database.trimmed().isEmpty() && !name.trimmed().isEmpty() &&
        !target.database.contains(QChar::Null) && !name.contains(QChar::Null) &&
        name.compare("system", Qt::CaseInsensitive) != 0 && !isSystemCatalogNode(profile.driver, target),
        "请选择用户 Catalog 下的 Schema。");
    return quoteIdentifier(target.database, profile.driver) + "." + quoteIdentifier(name, profile.driver);
}

bool supportsNamespace(DatabaseKind driver,NamespaceKind kind) {
    if (isInterSystems(driver)) return kind==NamespaceKind::Database || driver==DatabaseKind::Iris;
    if (isStreamingSql(driver)) return true;
    if (driver==DatabaseKind::Ignite3) return kind==NamespaceKind::Schema;
    if (isTrinoFamily(driver)) return kind==NamespaceKind::Schema;
    if (driver==DatabaseKind::Teradata || driver==DatabaseKind::GBase8a || driver==DatabaseKind::Neo4j || driver==DatabaseKind::Databend || driver==DatabaseKind::Tdengine || driver==DatabaseKind::IoTDb || driver==DatabaseKind::CnosDb) return kind==NamespaceKind::Database;
    if (driver==DatabaseKind::Phoenix) return kind==NamespaceKind::Schema;
    if (driver==DatabaseKind::Exasol || driver==DatabaseKind::Vertica || driver==DatabaseKind::BigQuery || isSpanner(driver) || driver==DatabaseKind::SapHana) return kind==NamespaceKind::Schema;
    if (driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql) return true;
    if(kind==NamespaceKind::Schema)return usesTranswarpWarehouse(driver) || driver==DatabaseKind::Hive || usesSparkObjectDialect(driver) || usesNativePostgres(driver) || driver==DatabaseKind::OpenGauss ||
        usesPostgresDatabaseCatalogJdbc(driver) ||
        driver==DatabaseKind::DuckDb || driver==DatabaseKind::SQLServer || usesOracleSql(driver) ||
        supportsRestrictedSchemaDdl(driver) || isCqlFamily(driver);
    return driver==DatabaseKind::SQLite || driver==DatabaseKind::Impala || isMySqlFamily(driver) || isAnalyticalMySql(driver) ||
        usesNativePostgres(driver) || usesPostgresDatabaseCatalogJdbc(driver) || driver==DatabaseKind::ClickHouse || driver==DatabaseKind::SQLServer ||
        isMongoFamily(driver) || driver==DatabaseKind::Firebird;
}
bool supportsDb2SchemaCascade(const QString& name) {
    return !name.trimmed().isEmpty() && name.toUtf8().size() <= 128 &&
        !name.contains(QChar(0)) && !protectedSchema(DatabaseKind::Db2, name);
}
bool supportsNamespaceDrop(DatabaseKind driver,NamespaceKind kind) {
    return driver != DatabaseKind::SQLite && driver != DatabaseKind::OceanBaseOracle && supportsNamespace(driver,kind);
}
QString dropNamespaceSql(const ConnectionProfile& profile,NamespaceKind kind,const QString& name,bool cascade) {
    require(!profile.readOnly,"只读连接不能删除数据库或 Schema。");
    require(supportsNamespaceDrop(profile.driver,kind),"此驱动不支持删除该类型对象。");
    if (isInterSystems(profile.driver))
        return interSystemsNamespaceSql(profile.driver,kind,name,true,cascade);
    if (isStreamingSql(profile.driver)) {
        require(name==name.trimmed() && !name.isEmpty() && !name.contains(QChar::Null) && name.toUtf8().size()<=63,
                "请输入有效的命名空间名称。");
        const auto isSchema=kind==NamespaceKind::Schema;
        CatalogNode target;
        target.kind=isSchema ? "schema" : "database";
        if (isSchema) target.schema=name;
        else target.database=name;
        require(!isSystemCatalogNode(profile.driver,target),"系统目录仅供查看。");
        require(profile.driver==DatabaseKind::Materialize || isSchema || !cascade,"RisingWave 数据库删除不接受 CASCADE。");
        return QString(isSchema ? "DROP SCHEMA " : "DROP DATABASE ")+quoteIdentifier(name,profile.driver)+
            (cascade ? " CASCADE;" : profile.driver==DatabaseKind::Materialize ? " RESTRICT;" : ";");
    }
    if (profile.driver==DatabaseKind::Ignite3) {
        require(!protectedSchema(profile.driver,name),"请选择 Ignite 3 用户 Schema。");
        return "DROP SCHEMA "+ignite3Identifier(name)+(cascade?" CASCADE;":" RESTRICT;");
    }
    if (isTrinoFamily(profile.driver)) {
        require(!cascade || profile.driver!=DatabaseKind::PrestoSql,"PrestoSQL 350 只能删除空 Schema。");
        return "DROP SCHEMA " + qualifiedTrinoSchema(profile, name) + (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (profile.driver==DatabaseKind::IoTDb) return "DROP DATABASE "+iotdbNamespaceName(profile,name)+";";
    if (profile.driver==DatabaseKind::CnosDb) {
        CatalogNode node;
        node.kind="database";
        node.database=name;
        require(!isSystemCatalogNode(profile.driver,node),"请选择 CnosDB 用户数据库");
        return "DROP DATABASE "+cnosDbIdentifier(name)+";";
    }
    if (profile.driver==DatabaseKind::Tdengine) {
        CatalogNode node;
        node.kind="database";
        node.database=node.name=name;
        require(!isSystemCatalogNode(profile.driver,node),"请选择 TDengine 用户数据库。");
        return "DROP DATABASE "+tdengineIdentifier(name)+";";
    }
    if (profile.driver==DatabaseKind::Teradata) {
        CatalogNode node;
        node.kind="database";
        node.database=name;
        require(!name.trimmed().isEmpty() && name.toUtf8().size()<=128 && !name.contains(QChar::Null) &&
            !isSystemCatalogNode(profile.driver,node),"请选择 Teradata 用户数据库。");
        const auto target=quoteIdentifier(name,profile.driver);
        return (cascade?"DELETE DATABASE "+target+" ALL;\n":QString{})+"DROP DATABASE "+target+";";
    }
    if (profile.driver==DatabaseKind::Phoenix) {
        CatalogNode node;
        node.kind="schema";
        node.schema=name;
        require(!cascade && !name.isEmpty() && !name.contains(QChar::Null) && !isSystemCatalogNode(profile.driver,node),
            "Phoenix 仅支持删除用户范围内的空 Schema。");
        return "DROP SCHEMA "+quoteIdentifier(name,profile.driver)+";";
    }
    if (profile.driver==DatabaseKind::GBase8a) {
        CatalogNode node;
        node.kind="database";
        node.database=name;
        require(!isSystemCatalogNode(profile.driver,node) && !name.isEmpty() && !name.contains(QChar(0)),"请选择用户数据库。");
        return "DROP DATABASE "+quoteIdentifier(name,profile.driver)+";";
    }
    if (profile.driver==DatabaseKind::Neo4j) return neo4jDatabaseDdl(name,true,cascade);
    if (profile.driver==DatabaseKind::Exasol || profile.driver==DatabaseKind::Vertica || profile.driver==DatabaseKind::SapHana) {
        CatalogNode schema;
        schema.kind="schema";
        schema.schema=name;
        require(!name.trimmed().isEmpty() && !name.contains(QChar(0)) &&
            !isSystemCatalogNode(profile.driver,schema),"请选择用户 Schema。");
        return "DROP SCHEMA "+quoteIdentifier(name,profile.driver)+(cascade?" CASCADE":" RESTRICT");
    }
    if (isSpanner(profile.driver)) {
        require(!cascade,"Spanner 删除 Schema 前需要移除其中的对象。");
        CatalogNode node;
        node.schema=name;
        node.object=name;
        require(!name.isEmpty() && (profile.driver!=DatabaseKind::SpannerPostgres || name!="public") &&
                !isSystemCatalogNode(profile.driver,node),"请选择 Spanner 用户 Schema。");
        node.schema.clear();
        return "DROP SCHEMA "+spannerObjectName(profile,node)+";";
    }
    if (profile.driver==DatabaseKind::BigQuery)
        return "DROP SCHEMA "+bigQueryDatasetName(profile.database.section('.',0,0),name)+(cascade?" CASCADE;":" RESTRICT;");
    if (profile.driver == DatabaseKind::Firebird) {
        const auto target = firebirdDatabaseLocation(name);
        require(!cascade && !profile.http.enabled && target == profile.database,
                "请从当前 Firebird 数据库的菜单删除。");
        return "DROP DATABASE;";
    }
    if (isMongoFamily(profile.driver)) {
        userMongoDatabase(name);
        require(!cascade, "MongoDB 原生数据库删除包含其集合及数据。");
        return "{\"dropDatabase\": 1}";
    }
    if (isCqlFamily(profile.driver)) {
        userKeyspace(name);
        require(!cascade, "键空间原生删除包含其内容。");
        return "DROP KEYSPACE " + quoteIdentifier(name, profile.driver) + ";";
    }
    identifier(name,profile.driver);
    CatalogNode target;
    target.kind = kind == NamespaceKind::Database ? "database" : "schema";
    target.name = name;
    const bool oceanBaseDatabase = profile.driver == DatabaseKind::OceanBase && kind == NamespaceKind::Database;
    require(oceanBaseDatabase || !isSystemCatalogNode(profile.driver, target),
            "系统数据库与 Schema 不能通过此入口删除。");
    if (profile.driver==DatabaseKind::Impala) {
        require(name.compare("default",Qt::CaseInsensitive)!=0 && !name.startsWith("_impala",Qt::CaseInsensitive),
            "Impala 系统数据库不能删除。");
        require(!name.isEmpty() && !name.contains(QChar(0)),"Impala 数据库名无效。");
        return "DROP DATABASE "+quoteIdentifier(name,profile.driver)+(cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (usesSparkObjectDialect(profile.driver)) {
        CatalogNode node;
        node.kind="schema";
        node.schema=name;
        require(!(profile.sparkJdbcSchema.isNull() || profile.database=="spark_catalog") ||
            name.compare("default",Qt::CaseInsensitive)!=0,"Spark 内置 default Schema 不能删除。");
        return "DROP NAMESPACE "+sparkNamespaceSql(profile,node)+(cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (profile.driver==DatabaseKind::Hive || usesTranswarpWarehouse(profile.driver)) {
        require(name.compare("default",Qt::CaseInsensitive)!=0,"默认 Schema 由 Hive 管理。");
        return "DROP DATABASE "+quoteIdentifier(name,profile.driver)+(cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (profile.driver==DatabaseKind::DatabricksSql) {
        const bool catalog=kind==NamespaceKind::Database;
        CatalogNode node{catalog ? "database" : "schema",name,
            catalog ? name : profile.database,catalog ? QString{} : name,{},{},{},true,{},{}};
        require(!isSystemCatalogNode(profile.driver,node) &&
            !(catalog && name.compare("hive_metastore",Qt::CaseInsensitive)==0),"系统命名空间由 Databricks 管理。");
        return "DROP "+QString(catalog ? "CATALOG " : "SCHEMA ")+databricksQualifiedName(profile,node)+
            (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (profile.driver==DatabaseKind::Snowflake) {
        CatalogNode node;
        const bool database=kind==NamespaceKind::Database;
        node.kind=database ? "database" : "schema";
        node.database=database ? name : profile.database;
        if (!database) node.schema=name;
        require(!isSystemCatalogNode(profile.driver,node),"系统数据库与 Schema 不能通过此入口删除。");
        return "DROP "+QString(database ? "DATABASE " : "SCHEMA ")+snowflakeQualifiedName(profile,node)+
            (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if ((profile.driver==DatabaseKind::TimescaleDb || profile.driver==DatabaseKind::OpenGauss ||
        usesPostgresDatabaseCatalogJdbc(profile.driver)) && kind==NamespaceKind::Schema) {
        CatalogNode target;
        target.kind="schema";
        target.schema=name;
        target.database=profile.database;
        require(!isSystemCatalogNode(profile.driver,target),"系统 Schema 不能通过此入口删除。");
    }
    if (profile.driver==DatabaseKind::CockroachDb && kind==NamespaceKind::Database) {
        CatalogNode node;
        node.kind="database";
        node.database=name;
        require(!isSystemCatalogNode(profile.driver,node),"不能删除系统数据库。");
        return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (usesPostgresDatabaseCatalogJdbc(profile.driver) && kind == NamespaceKind::Database) {
        CatalogNode node;
        node.kind = "database";
        node.database = name;
        const auto maintenance=profile.driver==DatabaseKind::UxDb ? "uxdb" : "postgres";
        require(!cascade && !isSystemCatalogNode(profile.driver,node) && name.compare(maintenance,Qt::CaseInsensitive)!=0,
                "请选择用户数据库并使用普通 DROP DATABASE。");
        return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + ";";
    }
    if ((usesPostgresCatalogDdl(profile.driver) || profile.driver==DatabaseKind::YugabyteDb) && kind == NamespaceKind::Database) {
        require(name != "template0" && name != "template1", "内置模板数据库不能通过此入口删除。");
        if (profile.driver==DatabaseKind::CustomPostgres)
            return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + (cascade ? " WITH (FORCE);" : ";");
        if (profile.driver==DatabaseKind::HighGo || usesGaussWireCatalog(profile.driver) ||
            usesPostgresCoordinator(profile.driver))
            require(!cascade && name.compare(profile.driver==DatabaseKind::HighGo ? "highgo" : "postgres",Qt::CaseInsensitive)!=0,"请选择用户数据库并使用普通 DROP DATABASE。");
        return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + ";";
    }
    if (profile.driver == DatabaseKind::SQLServer) {
        CatalogNode node;
        node.database = kind==NamespaceKind::Database ? name : profile.database;
        node.schema = kind==NamespaceKind::Schema ? name : QString{};
        node.kind = kind==NamespaceKind::Database ? "database" : "schema";
        require(!isSystemCatalogNode(profile.driver,node),"此入口只删除用户数据库和 Schema。");
        if (kind==NamespaceKind::Database)
            return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + ";";
        if (cascade) return sqlServerCascadePreview(profile,node);
    }
    if (profile.driver==DatabaseKind::Doltgres) {
        require(!cascade,"DoltgreSQL 不支持在此处级联删除。");
        if (kind==NamespaceKind::Schema)
            require(!protectedSchema(profile.driver,name),"请选择用户 Schema。");
        if (kind==NamespaceKind::Database) {
            require(!name.contains('/') && !name.contains('\\') && name.compare("postgres",Qt::CaseInsensitive)!=0,
                    "只能删除完整的 DoltgreSQL 用户库。分支和历史版本通过版本控制管理。");
            return "DROP DATABASE "+quoteIdentifier(name,profile.driver)+";";
        }
    }
    if (kind == NamespaceKind::Database && profile.driver == DatabaseKind::Dolt) {
        require(!cascade && !name.contains('/') && !name.contains('\\') && !name.contains('.') &&
                !QStringList{"mysql", "sys", "information_schema", "performance_schema", "dolt_cluster"}
                    .contains(name, Qt::CaseInsensitive),
                "只能删除完整的 Dolt 用户仓库。分支和历史版本请通过版本控制管理。");
        return "DROP DATABASE " + quoteIdentifier(name, profile.driver) + ";";
    }
    if (kind == NamespaceKind::Database &&
        (profile.driver == DatabaseKind::OceanBase || profile.driver == DatabaseKind::PolarDbMySql ||
         profile.driver == DatabaseKind::PolarDbX || profile.driver == DatabaseKind::PolarDbXStandard ||
         profile.driver == DatabaseKind::GreatSql || profile.driver == DatabaseKind::TdSql ||
         profile.driver == DatabaseKind::GoldenDb || profile.driver == DatabaseKind::CustomMySql)) {
        require(!QStringList{"mysql","sys","information_schema","performance_schema","oceanbase","__recyclebin","__cdc__","__meta_db__","sysdb","__tencentdb__"}
                 .contains(name,Qt::CaseInsensitive), "此入口只删除用户数据库。");
        return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + ";";
    }
    if (kind == NamespaceKind::Schema && profile.driver == DatabaseKind::DuckDb) {
        require(!protectedSchema(profile.driver, name), "此入口只操作用户 Schema。");
        require(!profile.database.isEmpty(), "请先选择 DuckDB 数据库文件。");
        return "DROP SCHEMA " + quoteIdentifier(name, profile.driver) + (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if (kind == NamespaceKind::Schema && profile.driver == DatabaseKind::Db2 && cascade) {
        require(!profile.http.enabled && !profile.database.isEmpty(), "请选择 Db2 用户 Schema。");
        require(supportsDb2SchemaCascade(name), "请选择完整的 Db2 用户 Schema 名称。");
        auto exact = name;
        exact.replace("'", "''");
        return "-- 诊断表名称在执行时由应用分配\nCALL SYSPROC.ADMIN_DROP_SCHEMA('" +
            exact + "', NULL, ?, ?);";
    }
    if (kind == NamespaceKind::Schema && supportsRestrictedSchemaDdl(profile.driver)) {
        require(!protectedSchema(profile.driver, name), "此入口只操作用户 Schema。");
        require(!cascade || supportsObjectCascade(profile.driver, "schema"), "此数据库不支持级联删除 Schema。");
        return "DROP SCHEMA " + quoteIdentifier(name, profile.driver) + (cascade ? " CASCADE;" : " RESTRICT;");
    }
    if ((profile.driver==DatabaseKind::ClickHouse || profile.driver==DatabaseKind::Databend || hasOlapWorkbench(profile.driver)) && kind==NamespaceKind::Database) {
        CatalogNode node;
        node.kind="database";
        node.database=name;
        require(!isSystemCatalogNode(profile.driver,node),"系统数据库不能删除。");
        return "DROP DATABASE " + quoteIdentifier(name,profile.driver) + (profile.driver==DatabaseKind::ClickHouse?" SYNC;":";");
    }
    if(cascade) {
        require(kind==NamespaceKind::Schema && supportsObjectCascade(profile.driver,"schema"),"此数据库不支持级联删除该类命名空间。");
        const auto system=name.toLower();
        require(!(usesNativePostgres(profile.driver) && (system.startsWith("pg_") || system=="information_schema")) &&
                !(profile.driver==DatabaseKind::Oracle && (system=="sys" || system=="system")),
                "此菜单只操作用户 Schema。");
    }
    if(kind==NamespaceKind::Schema && profile.driver!=DatabaseKind::Oracle)
        require(!profile.database.isEmpty(),"请先选择 Schema 所属数据库。");
    const auto object=kind==NamespaceKind::Database?"DATABASE":
        profile.driver==DatabaseKind::Oracle?"USER":"SCHEMA";
    return QString("DROP %1 %2%3;").arg(object,quoteIdentifier(name,profile.driver),cascade?" CASCADE":"");
}
static QString neo4jWaitError(const QueryResult& result) {
    if (!result.error.isEmpty() || result.cancelled) return result.error;
    const auto success=result.columns.indexOf("success");
    if (success<0 || result.rows.isEmpty() || result.truncated || result.cellTruncated)
        return "Neo4j 没有返回完整的数据库操作状态，请刷新后核对。";
    const auto message=result.columns.indexOf("message");
    for (const auto& row : result.rows)
        if (!row.value(success).toBool())
            return "Neo4j 数据库操作未在所有服务器完成。"+row.value(message).toString();
    return {};
}
NamespaceResult dropNamespace(const ConnectionProfile& profile,NamespaceKind kind,const QString& name,
                              const Cancellation& cancel,bool cascade,const QString& expectedIdentity) {
    NamespaceResult result;
    try {
        const auto sql=dropNamespaceSql(profile,kind,name,cascade);
        if(cancel->load()){result.cancelled=true;return result;}
        if (profile.driver == DatabaseKind::Firebird) {
#ifdef NAVIDOG_HAS_FIREBIRD
            return changeFirebirdDatabase(profile, {}, false, cancel);
#else
            require(false,"此构建未包含 Firebird 客户端。");
#endif
        }
        auto administration=profile;
        if (isInterSystems(profile.driver)) {
            administration.advanced.initialSql.clear();
            if (kind==NamespaceKind::Database) administration.database="%SYS";
        }
        if (profile.driver==DatabaseKind::Teradata) {
            administration.advanced.initialSql.clear();
            auto db=connectDatabase(administration);
            const auto read=[&](const QString& statement,const QVector<QVariant>& values=QVector<QVariant>{}) {
                const auto reply=values.isEmpty()?db->execute(statement,{2,16384,8192},cancel):
                    db->executeBound(statement,values,{2,16384,8192},cancel);
                if (reply.cancelled || cancel->load()) {
                    result.cancelled=true;
                    require(false,"操作已停止。");
                }
                require(reply.error.isEmpty(),reply.error);
                return reply;
            };
            const auto target=read("SELECT OwnerName,CreateTimeStamp FROM DBC.DatabasesV WHERE DatabaseName=? AND DBKind='D'",{name});
            require(!target.truncated && !target.cellTruncated && target.rows.size()==1 &&
                (expectedIdentity.isEmpty() || target.rows.front().value(1).toString()==expectedIdentity),
                "Teradata 数据库身份已变化，请刷新后重新确认。");
            const auto children=read("SELECT TOP 1 DatabaseName FROM DBC.DatabasesV WHERE OwnerName=? AND DatabaseName<>?",{name,name});
            require(children.rows.isEmpty(),"数据库仍拥有子库或用户，请先转移其所有权。");
            const auto owner=target.rows.front().value(0).toString();
            require(!owner.isEmpty() && !owner.contains(QChar::Null) && owner.compare(name,Qt::CaseInsensitive)!=0,
                "无法确认目标数据库的所有者。");
            read("DATABASE "+quoteIdentifier(owner,profile.driver));
            const auto quoted=quoteIdentifier(name,profile.driver);
            if (cascade) {
                read("DELETE DATABASE "+quoted+" ALL");
                result.partial=true;
            }
            read("DROP DATABASE "+quoted);
            result.applied=true;
            result.partial=false;
            return result;
        }
        if (profile.driver==DatabaseKind::Neo4j) {
            administration.database="system";
            administration.advanced.initialSql.clear();
        }
        if (profile.driver==DatabaseKind::BigQuery) {
            administration.database=profile.database.section('.',0,0)+"."+name;
            administration.advanced.initialSql.clear();
        }
        if (profile.driver==DatabaseKind::Impala) {
            administration.database="default";
            administration.advanced.initialSql.clear();
        }
        if (profile.driver==DatabaseKind::Hive || usesTranswarpWarehouse(profile.driver)) {
            administration.database="default";
            administration.advanced.initialSql.clear();
        }
        if (isTrinoFamily(profile.driver) || profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql) administration.advanced.initialSql.clear();
        if ((profile.driver==DatabaseKind::DatabricksSql || profile.driver==DatabaseKind::Tdengine || profile.driver==DatabaseKind::IoTDb || profile.driver==DatabaseKind::CnosDb) &&
            kind==NamespaceKind::Database) administration.database.clear();
        if (profile.driver==DatabaseKind::Tdengine || profile.driver==DatabaseKind::IoTDb || profile.driver==DatabaseKind::CnosDb) administration.advanced.initialSql.clear();
        if (profile.driver == DatabaseKind::SQLServer && kind == NamespaceKind::Schema && cascade) {
            administration.advanced.initialSql.clear();
            auto db=connectDatabase(administration);
            CatalogNode scope;
            scope.kind="schema";
            scope.database=profile.database;
            scope.schema=name;
            executeSqlServerCascade(*db,administration,scope,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver == DatabaseKind::Db2 && kind == NamespaceKind::Schema && cascade) {
            administration.advanced.initialSql.clear();
            auto db = connectDatabase(administration);
            return db->dropDb2Schema(name, cancel);
        }
        if (isCqlFamily(profile.driver)) administration.database.clear();
        if (usesPostgresDatabaseCatalogJdbc(profile.driver) || profile.driver==DatabaseKind::CustomPostgres)
            administration.advanced.initialSql.clear();
        if (usesTypedPgwireValues(profile.driver) && kind == NamespaceKind::Database) {
            administration.advanced.initialSql.clear();
            if (profile.driver == DatabaseKind::TimescaleDb) administration.driver = DatabaseKind::PostgreSQL;
        }
        if (profile.driver == DatabaseKind::DuckDb || profile.driver == DatabaseKind::OceanBase ||
            profile.driver == DatabaseKind::PolarDbMySql || profile.driver == DatabaseKind::PolarDbX ||
            profile.driver == DatabaseKind::PolarDbXStandard || profile.driver == DatabaseKind::GreatSql ||
            profile.driver == DatabaseKind::Dolt || profile.driver == DatabaseKind::TdSql || profile.driver == DatabaseKind::GoldenDb ||
            profile.driver == DatabaseKind::CustomMySql || profile.driver==DatabaseKind::Doltgres)
            administration.advanced.initialSql.clear();
        if(kind==NamespaceKind::Database) {
            if(isStreamingSql(profile.driver)) {
                require(profile.database!=name && !profile.database.isEmpty(),
                        "请从另一数据库连接执行删除。");
                administration.advanced.initialSql.clear();
            }
            if(profile.driver==DatabaseKind::SQLServer) {
                administration.database="master";
                administration.advanced.initialSql.clear();
            }
            else if(isMongoFamily(profile.driver))administration.database=name;
            else if(profile.driver==DatabaseKind::Doltgres) administration.database="postgres";
            else if((usesNativePostgres(profile.driver) || usesPostgresDatabaseCatalogJdbc(profile.driver)) &&
                    (profile.database==name || profile.database.isEmpty())) {
                const auto maintenance = profile.driver==DatabaseKind::CockroachDb ? QString("defaultdb") :
                    profile.driver==DatabaseKind::YugabyteDb ? QString("yugabyte") :
                    profile.driver==DatabaseKind::Kingbase ? QString("test") :
                    profile.driver==DatabaseKind::UxDb ? QString("uxdb") :
                    profile.driver==DatabaseKind::HighGo ? QString("highgo") : QString("postgres");
                administration.database = name==maintenance ?
                    (isDistributedPostgres(profile.driver) ? QString("postgres") : QString("template1")) : maintenance;
            } else if(isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver)) administration.database.clear();
            else if((profile.driver==DatabaseKind::ClickHouse || profile.driver==DatabaseKind::Databend) && (profile.database==name || profile.database.isEmpty()))
                administration.database = name=="default" ? "system" : "default";
        }
        auto db=connectDatabase(administration);
        if (isInterSystems(profile.driver) && kind==NamespaceKind::Schema)
            require(interSystemsSupportsSchemaDdl(db->serverVersion()),"显式 Schema DDL 需要 IRIS 2022.3 或更新版本。");
        if (isStreamingSql(administration.driver)) {
            const auto sql=administration.driver==DatabaseKind::Materialize ?
                (kind==NamespaceKind::Database ? "SELECT id FROM mz_catalog.mz_databases WHERE name=$1" :
                    "SELECT s.id FROM mz_catalog.mz_schemas s JOIN mz_catalog.mz_databases d ON d.id=s.database_id"
                    " WHERE d.name=current_database() AND s.name=$1") :
                (kind==NamespaceKind::Database ? "SELECT id::text FROM rw_catalog.rw_databases WHERE name=$1" :
                    "SELECT id::text FROM rw_catalog.rw_schemas WHERE name=$1");
            const auto identity=db->executeBound(sql,
                {name},{2,8192,1024},cancel);
            if (identity.cancelled || cancel->load()) {result.cancelled=true;return result;}
            require(identity.error.isEmpty(),identity.error);
            require(!identity.truncated && !identity.cellTruncated && identity.rows.size()==1 &&
                (expectedIdentity.isEmpty() || identity.rows.front().value(0).toString()==expectedIdentity),
                "命名空间身份已变化，请刷新目录。");
        }
        if (administration.driver==DatabaseKind::Kyuubi)
            require(kyuubiSparkSession(*db,administration,cancel),"当前 Kyuubi 后端不支持 Spark Schema。");
        if(cancel->load()){result.cancelled=true;return result;}
        if (usesPostgresDatabaseCatalogJdbc(profile.driver) || profile.driver==DatabaseKind::HighGo || usesGaussWireCatalog(profile.driver) ||
            usesPostgresCoordinator(profile.driver) || profile.driver==DatabaseKind::Doltgres ||
            profile.driver==DatabaseKind::CustomPostgres) {
            const auto current = requirePostgresJdbcDatabase(*db,kind==NamespaceKind::Schema ? profile.database : QString{},cancel,profile.driver);
            if (kind==NamespaceKind::Database) {
                require(current!=name,"请从另一数据库连接执行删除。");
                if (profile.driver==DatabaseKind::CustomPostgres && cascade) {
                    const auto version=db->execute("SELECT current_setting('server_version_num')::int",{1,4096,1024},cancel);
                    require(version.error.isEmpty(),version.error);
                    if (version.cancelled || cancel->load()) {result.cancelled=true;return result;}
                    require(!version.truncated && !version.cellTruncated && version.rows.size()==1 &&
                        version.rows.front().value(0).toInt()>=130000,
                        "使用 FORCE 删除数据库需要 PostgreSQL 13 或以上的相应能力。");
                }
                const auto identity=db->executeBound(
                    "SELECT oid::text FROM " + PostgresCatalogNames(profile.driver).object("database") +
                    (usesPostgresJdbcBindings(profile.driver) ? " WHERE datname=?" : " WHERE datname=$1") + " AND NOT datistemplate",
                    {name},{2,8192,1024},cancel);
                require(identity.error.isEmpty(),identity.error);
                if (identity.cancelled || cancel->load()) {result.cancelled=true;return result;}
                require(!identity.truncated && !identity.cellTruncated && identity.rows.size()==1 &&
                    !expectedIdentity.isEmpty() && identity.rows.front().value(0).toString()==expectedIdentity,
                    "数据库已变化，请刷新目录并重新确认删除。");
            }
        }
        if (profile.driver==DatabaseKind::DatabricksSql) {
            const bool catalog=kind==NamespaceKind::Database;
            const CatalogNode selected{catalog ? "database" : "schema",name,
                catalog ? name : profile.database,catalog ? QString{} : name,{},{},{},true,{},{}};
            readDatabricksObject(*db,administration,selected,cancel);
        }
        if (profile.driver==DatabaseKind::Snowflake) {
            CatalogNode parent;
            if (kind==NamespaceKind::Schema) {
                parent.kind="database";
                parent.database=profile.database;
            }
            const auto catalog=loadSnowflakeCatalog(*db,administration,parent,cancel);
            if (catalog.cancelled || cancel->load()) { result.cancelled=true; return result; }
            require(catalog.error.isEmpty(),catalog.error);
            const auto found=std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),[&](const auto& node) {
                return node.name==name && !expectedIdentity.isEmpty() && node.key==expectedIdentity;
            });
            require(found!=catalog.nodes.cend(),"命名空间已变化，请刷新目录并重新确认删除。");
            require(found->detail.compare("IMPORTED DATABASE",Qt::CaseInsensitive)!=0,
                    "共享数据库请通过 Snowflake 的共享管理操作。");
        }
        if (isMongoFamily(profile.driver)) {
            const auto listed = db->execute(mongoDatabaseLookupCommand(name), {2, 8192, 4096}, cancel);
            if (listed.cancelled || cancel->load()) { result.cancelled = true; return result; }
            require(listed.error.isEmpty(), listed.error);
            require(!listed.truncated && !listed.cellTruncated && listed.rows.size() == 1 &&
                QJsonDocument::fromJson(listed.rows.front().value(0).toString().toUtf8()).object().value("name").toString() == name,
                "无法确认目标数据库，请刷新目录后重试。");
        }
        if (profile.driver==DatabaseKind::Neo4j) {
            const auto selected=db->execute("SHOW DATABASE "+neo4jIdentifier(name)+" YIELD name,type,databaseID",
                                            {64,65536,2048},cancel);
            require(selected.error.isEmpty(),selected.error);
            if (selected.cancelled || cancel->load()) { result.cancelled=true;return result; }
            require(!selected.rows.isEmpty() && !selected.truncated && !selected.cellTruncated &&
                std::all_of(selected.rows.cbegin(),selected.rows.cend(),[&](const auto& row) {
                    return row.value(0).toString()==name && row.value(1).toString()=="standard" &&
                        (expectedIdentity.isEmpty() || row.value(2).toString()==expectedIdentity);
                }),"数据库已变化或不是标准用户库，请刷新后重新确认删除。");
        }
        if (profile.driver == DatabaseKind::Dameng && kind == NamespaceKind::Schema) {
            const auto owner = db->executeBound("SELECT USERNAME FROM SYS.ALL_USERS WHERE USERNAME=?", {name},
                {2, 8192, 512}, cancel);
            if (owner.cancelled || cancel->load()) { result.cancelled = true; return result; }
            require(owner.error.isEmpty(), owner.error);
            require(!owner.truncated && !owner.cellTruncated && owner.rows.isEmpty(),
                "与数据库用户同名的默认 Schema 需要通过用户管理处理。");
        }
        const auto executed=db->execute(sql,{},cancel);
        result.error=profile.driver==DatabaseKind::Neo4j ? neo4jWaitError(executed) : executed.error;
        result.cancelled=executed.cancelled;
        result.applied=result.error.isEmpty() && !result.cancelled;
    } catch(const std::exception& e){result.error=QString::fromUtf8(e.what());}
    return result;
}
QString namespaceSql(const ConnectionProfile& p,const NamespaceDraft& d) {
    require(!p.readOnly,"只读连接不能创建数据库或 Schema。");
    require(supportsNamespace(p.driver,d.kind),"此驱动不支持直接创建该类型对象。");
    if (isInterSystems(p.driver))
        return interSystemsNamespaceSql(p.driver,d.kind,d.name.trimmed(),false);
    if (isStreamingSql(p.driver)) {
        const auto isSchema=d.kind==NamespaceKind::Schema;
        const auto name=d.name.trimmed();
        require(!name.isEmpty() && !name.contains(QChar::Null) && name.toUtf8().size()<=63,
                "请输入有效的命名空间名称。");
        return QString(isSchema ? "CREATE SCHEMA " : "CREATE DATABASE ")+quoteIdentifier(name,p.driver)+";";
    }
    if (p.driver==DatabaseKind::Ignite3) {
        require(!protectedSchema(p.driver,d.name.trimmed()),"请选择 Ignite 3 用户 Schema 名称。");
        return "CREATE SCHEMA "+ignite3Identifier(d.name.trimmed())+";";
    }
    if (p.driver==DatabaseKind::Teradata) {
        CatalogNode node;
        node.kind="database";
        node.database=d.name.trimmed();
        require(!node.database.isEmpty() && node.database.toUtf8().size()<=128 &&
            !node.database.contains(QChar::Null) && !isSystemCatalogNode(p.driver,node),"请输入 Teradata 用户数据库名称。");
        require(d.owner.toUtf8().size()<=128 && !d.owner.contains(QChar::Null) && d.quotaMiB>=0,
            "请输入有效的所有者和永久空间。");
        const auto owner=d.owner.trimmed();
        return "CREATE DATABASE "+quoteIdentifier(node.database,p.driver)+
            (owner.isEmpty()?QString{}:" FROM "+quoteIdentifier(owner,p.driver))+
            " AS PERMANENT = "+QString::number(qint64(d.quotaMiB)*1024*1024)+" BYTES;";
    }
    if (isTrinoFamily(p.driver))
        return "CREATE SCHEMA " + qualifiedTrinoSchema(p, d.name.trimmed()) + ";";
    if (p.driver==DatabaseKind::Neo4j) return neo4jDatabaseDdl(d.name.trimmed(),false);
    if (p.driver==DatabaseKind::IoTDb) return "CREATE DATABASE "+iotdbNamespaceName(p,d.name)+";";
    if (p.driver==DatabaseKind::CnosDb) {
        CatalogNode node;
        node.kind="database";
        node.database=d.name;
        require(!isSystemCatalogNode(p.driver,node),"请选择 CnosDB 用户数据库");
        return "CREATE DATABASE "+cnosDbIdentifier(d.name)+";";
    }
    if (p.driver==DatabaseKind::SapHana) {
        const auto name=d.name.trimmed();
        require(!name.isEmpty() && !name.contains(QChar(0)),"请输入 Schema 名称。");
        require(d.owner.isEmpty() || !d.owner.contains(QChar(0)),"请输入有效的 Schema 所有者。");
        return "CREATE SCHEMA "+quoteIdentifier(name,p.driver)+
            (d.owner.isEmpty()?QString{}:" OWNED BY "+quoteIdentifier(d.owner,p.driver));
    }
    if (isSpanner(p.driver)) {
        require(d.owner.isEmpty(),"Spanner 使用数据库角色管理 Schema 权限。");
        CatalogNode node;
        node.object=d.name;
        return "CREATE SCHEMA "+spannerObjectName(p,node)+";";
    }
    if (p.driver==DatabaseKind::BigQuery) {
        require(d.owner.isEmpty(),"BigQuery 数据集访问权限由 IAM 管理。");
        return "CREATE SCHEMA "+bigQueryDatasetName(p.database.section('.',0,0),d.name)+
            (p.bigQueryLocation.isEmpty()?QString{}:" OPTIONS(location="+bigQueryString(p.bigQueryLocation)+")")+";";
    }
    if (isCqlFamily(p.driver)) return keyspaceSql(p, d);
    if (isMongoFamily(p.driver)) return mongoCreateDatabaseCommand(d);
    if (p.driver == DatabaseKind::Firebird) {
        require(!p.http.enabled, "Firebird 数据库创建需要直连或 SSH 连接。");
        auto address = firebirdDatabaseLocation(d.name);
        address.replace("'","''");
        return "CREATE DATABASE '" + address + "' DEFAULT CHARACTER SET " + firebirdDatabaseCharset(d.charset) + ";";
    }
    if(usesOracleSql(p.driver)) {
        auto sql="-- 密码已隐藏；用户名保持输入的大小写。\n"+oracleUserSql(p.driver,d,false)+";";
        if(d.grantSession)sql+="\nGRANT CREATE SESSION TO "+quoteIdentifier(d.name,p.driver)+";";
        return sql;
    }
    if(p.driver==DatabaseKind::SQLite) {
        require(!d.filePath.trimmed().isEmpty() && QFileInfo(d.filePath).isAbsolute(),"请选择新数据库文件的完整路径。");
        return {}; // File operation, not an SQL statement.
    }
    identifier(d.name,p.driver);if(!d.owner.isEmpty())identifier(d.owner,p.driver);
    auto q=[&](const QString& name){return quoteIdentifier(name,p.driver);};
    if (p.driver==DatabaseKind::Tdengine) {
        CatalogNode node;
        node.kind="database";
        node.database=node.name=d.name;
        require(d.name.toUtf8().size()<=64 && !isSystemCatalogNode(p.driver,node),"TDengine 数据库名称无效。");
        return "CREATE DATABASE "+tdengineIdentifier(d.name)+";";
    }
    if (p.driver==DatabaseKind::Impala)
        return "CREATE DATABASE "+q(d.name)+";";
    if (usesSparkObjectDialect(p.driver)) {
        require(d.owner.isEmpty(),"Spark Schema 初始所有者由 Catalog 决定。");
        CatalogNode node;
        node.kind="schema";
        node.schema=d.name;
        return "CREATE NAMESPACE "+sparkNamespaceSql(p,node)+";";
    }
    if (p.driver==DatabaseKind::Hive || usesTranswarpWarehouse(p.driver)) {
        require(d.owner.isEmpty(),"创建者将成为 Hive Schema 的初始所有者。");
        return "CREATE DATABASE "+q(d.name)+";";
    }
    if (p.driver==DatabaseKind::DatabricksSql) {
        const bool catalog=d.kind==NamespaceKind::Database;
        const CatalogNode node{catalog ? "database" : "schema",d.name,
            catalog ? d.name : p.database,catalog ? QString{} : d.name,{},{},{},true,{},{}};
        require(!isSystemCatalogNode(p.driver,node) &&
            !(catalog && d.name.compare("hive_metastore",Qt::CaseInsensitive)==0),"此名称由 Databricks 保留。");
        require(d.owner.isEmpty(),"创建者将成为初始所有者。");
        return "CREATE "+QString(catalog ? "CATALOG " : "SCHEMA ")+databricksQualifiedName(p,node)+";";
    }
    if (p.driver==DatabaseKind::Snowflake) {
        CatalogNode node;
        const bool database=d.kind==NamespaceKind::Database;
        node.kind=database ? "database" : "schema";
        node.database=database ? d.name : p.database;
        if (!database) node.schema=d.name;
        require(!isSystemCatalogNode(p.driver,node),"此名称由 Snowflake 保留。");
        require(d.owner.isEmpty(),"创建者的当前角色将成为所有者。");
        return "CREATE "+QString(database ? "DATABASE " : "SCHEMA ")+snowflakeQualifiedName(p,node)+";";
    }
    if (p.driver==DatabaseKind::Phoenix) {
        CatalogNode node;
        node.kind="schema";
        node.schema=d.name;
        require(!isSystemCatalogNode(p.driver,node) && d.owner.isEmpty(),"请选择用户 Schema 名称。");
        return "CREATE SCHEMA "+q(d.name)+";";
    }
    if(d.kind==NamespaceKind::Schema) {
        require(!p.database.isEmpty() || p.driver==DatabaseKind::Exasol || p.driver==DatabaseKind::Vertica || supportsRestrictedSchemaDdl(p.driver), "请先选择数据库。");
        require(!protectedSchema(p.driver, d.name), "此名称由数据库保留。");
        if (navidog::usesNativePostgres(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver))
            require(!d.name.startsWith(PostgresCatalogNames(p.driver).prefix,Qt::CaseInsensitive),"此 Schema 前缀由系统保留。");
        require(p.driver!=DatabaseKind::DuckDb || d.owner.isEmpty(),"DuckDB Schema 没有所有者选项。");
        return "CREATE SCHEMA "+q(d.name)+(d.owner.isEmpty()?QString{}:" AUTHORIZATION "+q(d.owner))+";";
    }
    QString sql="CREATE DATABASE "+q(d.name);
    if(navidog::usesNativePostgres(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver)) {
        if (usesPostgresDatabaseCatalogJdbc(p.driver) || p.driver==DatabaseKind::Doltgres) {
            const auto name=d.name.toCaseFolded();
            const auto maintenance=p.driver==DatabaseKind::UxDb ? "uxdb" : "postgres";
            require(!QStringList{maintenance,"template0","template1"}.contains(name), "此数据库名称由系统保留。");
        }
        if (p.driver==DatabaseKind::Doltgres)
            require(!d.name.contains('/') && !d.name.contains('\\'),"数据库名称不能包含分支分隔符。");
        if(!d.owner.isEmpty())sql+=" OWNER "+q(d.owner);
        if (p.driver==DatabaseKind::OpenTenBase && !d.sqlCompatibility.isEmpty()) {
            require(QStringList{"postgresql","opentenbase_ora"}.contains(d.sqlCompatibility),
                    "请选择 PostgreSQL 或 Oracle 兼容模式。");
            sql+=" SQL MODE "+d.sqlCompatibility;
        } else if (p.driver==DatabaseKind::GBase8c && !d.sqlCompatibility.isEmpty()) {
            require(QStringList{"A","B","C","PG"}.contains(d.sqlCompatibility), "请选择 GBase 8c 的库级兼容模式。");
            sql+=" DBCOMPATIBILITY '"+d.sqlCompatibility+"'";
        }
    }else if(navidog::isMySqlFamily(p.driver)) {
        require(!d.name.contains('/') && !d.name.contains('\\') && !d.name.contains('.') && !d.name.endsWith(' '),"数据库名称不能包含 /、\\、. 或以空格结尾。");
        if(!d.charset.isEmpty())sql+=" CHARACTER SET "+option(d.charset);
        if(!d.collation.isEmpty())sql+=" COLLATE "+option(d.collation);
    }else if(p.driver==DatabaseKind::SQLServer && !d.collation.isEmpty())sql+=" COLLATE "+option(d.collation);
    return sql+";";
}
NamespaceOptions loadNamespaceOptions(const ConnectionProfile& p,NamespaceKind kind,const Cancellation& cancel, const QString& keyspace) {
    NamespaceOptions options;
    if (isInterSystems(p.driver)) return options;
    if (p.driver==DatabaseKind::Neo4j || p.driver==DatabaseKind::SapHana || p.driver==DatabaseKind::Phoenix || isTrinoFamily(p.driver)) return options;
    if(p.driver==DatabaseKind::SQLite || p.driver==DatabaseKind::BigQuery || isSpanner(p.driver) || p.driver==DatabaseKind::Hive || usesTranswarpWarehouse(p.driver) || usesSparkObjectDialect(p.driver) || p.driver==DatabaseKind::Impala || p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql || isMongoFamily(p.driver))return options;
    try {
        require(supportsNamespace(p.driver,kind),"此驱动不支持该操作。");
        auto administration = p;
        if (isCqlFamily(p.driver)) administration.database.clear();
        if (usesPostgresDatabaseCatalogJdbc(p.driver)) administration.advanced.initialSql.clear();
        auto db=connectDatabase(administration);
        if (usesPostgresDatabaseCatalogJdbc(p.driver))
            requirePostgresJdbcDatabase(*db,administration.database,cancel,p.driver);
        auto read=[&](const QString& sql){QueryLimits limits;limits.maxRows=4096;limits.maxBytes=2*1024*1024;auto r=db->execute(sql,limits,cancel);require(r.error.isEmpty(),r.error);require(!r.cancelled,"选项加载已停止");require(!r.truncated,"选项过多，请直接输入名称");return r;};
        if (isCqlFamily(p.driver)) {
            if (!keyspace.isEmpty()) options.keyspace = readKeyspaceSettings(*db, keyspace, cancel);
            else {
                const auto rows = read("SELECT data_center FROM system.local").rows;
                if (!rows.isEmpty()) options.keyspaceDatacenter = rows.front().value(0).toString();
            }
        } else if(navidog::isMySqlFamily(p.driver) || p.driver==DatabaseKind::GBase8a) {
            for(const auto& row:read("SHOW CHARACTER SET").rows)options.charsets<<row[0].toString();
            for(const auto& row:read("SHOW COLLATION").rows){options.collations<<row[0].toString();options.collationCharsets<<row[1].toString();}
        }else if(navidog::usesNativePostgres(p.driver) || usesPostgresJdbcBindings(p.driver)) {
            for(const auto& row:read("SELECT rolname FROM " + PostgresCatalogNames(p.driver).object("roles") + " ORDER BY rolname").rows)options.owners<<row[0].toString();
        } else if (supportsRestrictedSchemaDdl(p.driver)) {
            const auto owners = p.driver == DatabaseKind::Db2
                ? "SELECT OWNER FROM SYSCAT.SCHEMATA WHERE OWNERTYPE='U' UNION SELECT RTRIM(CURRENT USER) FROM SYSIBM.SYSDUMMY1"
                : p.driver == DatabaseKind::Dameng ? "SELECT USERNAME FROM SYS.ALL_USERS ORDER BY USERNAME"
                : p.driver == DatabaseKind::HsqlDb
                  ? "SELECT AUTHORIZATION_NAME FROM INFORMATION_SCHEMA.AUTHORIZATIONS "
                    "WHERE AUTHORIZATION_NAME NOT IN ('PUBLIC','_SYSTEM') ORDER BY AUTHORIZATION_NAME"
                  : p.driver == DatabaseKind::Derby
                    ? "SELECT DISTINCT AUTHORIZATIONID FROM SYS.SYSSCHEMAS WHERE SCHEMANAME NOT LIKE 'SYS%' "
                      "UNION VALUES CURRENT USER"
                    : "SELECT USER_NAME FROM INFORMATION_SCHEMA.USERS ORDER BY USER_NAME";
            for (const auto& row : read(owners).rows) options.owners << row.value(0).toString();
        } else if (p.driver==DatabaseKind::Teradata) {
            for (const auto& row:read("SELECT DatabaseName FROM DBC.DatabasesVX WHERE DBKind IN ('D','U') ORDER BY DatabaseName").rows)
                options.owners<<row.value(0).toString();
        }else if(p.driver==DatabaseKind::SQLServer) {
            if(kind==NamespaceKind::Schema)for(const auto& row:read("SELECT name FROM sys.database_principals WHERE type IN ('S','U','G','R') ORDER BY name").rows)options.owners<<row[0].toString();
            else for(const auto& row:read("SELECT name FROM sys.fn_helpcollations() ORDER BY name").rows)options.collations<<row[0].toString();
        } else if (p.driver == DatabaseKind::OceanBaseOracle) {
            QueryResult tablespaces;
            try {
                tablespaces = read("SELECT tablespace_name FROM sys.dba_tablespaces ORDER BY tablespace_name");
            } catch (const std::exception& e) {
                const auto error = QString::fromUtf8(e.what());
                if (!error.contains("ORA-00942") && !error.contains("ORA-01031") &&
                    !error.contains("OBE-00942") && !error.contains("OBE-01031")) throw;
                tablespaces = read("SELECT tablespace_name FROM sys.user_tablespaces ORDER BY tablespace_name");
            }
            for (const auto& row : tablespaces.rows) options.tablespaces << row.value(0).toString();
        } else if (p.driver == DatabaseKind::Oracle) {
            QueryResult tablespaces;
            try{tablespaces=read("SELECT tablespace_name,contents FROM dba_tablespaces WHERE contents IN ('PERMANENT','TEMPORARY') ORDER BY tablespace_name");}
            catch(const std::exception& e){auto error=QString::fromUtf8(e.what());if(!error.contains("ORA-00942") && !error.contains("ORA-01031"))throw;tablespaces=read("SELECT tablespace_name,contents FROM user_tablespaces WHERE contents IN ('PERMANENT','TEMPORARY') ORDER BY tablespace_name");}
            for(const auto& row:tablespaces.rows)
                if(row[1].toString()=="TEMPORARY")options.temporaryTablespaces<<row[0].toString();else options.tablespaces<<row[0].toString();
        }
    }catch(const std::exception& e){options.error=QString::fromUtf8(e.what());}
    return options;
}
NamespaceResult createNamespace(const ConnectionProfile& p,const NamespaceDraft& d,const Cancellation& cancel) {
    NamespaceResult result;
    try {
        const auto sql=namespaceSql(p,d);
        if(cancel->load()){result.cancelled=true;return result;}
        if (p.driver == DatabaseKind::Firebird) {
#ifdef NAVIDOG_HAS_FIREBIRD
            auto target = p;
            target.database = firebirdDatabaseLocation(d.name);
            target.advanced.initialSql.clear();
            return changeFirebirdDatabase(target, firebirdDatabaseCharset(d.charset), true, cancel);
#else
            require(false,"此构建未包含 Firebird 客户端。");
#endif
        }
        if(p.driver==DatabaseKind::SQLite) {
            // Atomically reserve a new file. Never truncate or replace an existing database.
            QFile reservation(d.filePath);require(reservation.open(QIODevice::WriteOnly|QIODevice::NewOnly),"无法创建新文件（文件可能已存在）："+reservation.errorString());reservation.close();
            sqlite3* raw=nullptr;const auto path=QFile::encodeName(d.filePath);const auto opened=sqlite3_open_v2(path.constData(),&raw,SQLITE_OPEN_READWRITE,nullptr);
            QString error;if(opened!=SQLITE_OK)error=raw?QString::fromUtf8(sqlite3_errmsg(raw)):"SQLite 初始化失败";
            if(error.isEmpty() && sqlite3_exec(raw,"PRAGMA user_version=0;",nullptr,nullptr,nullptr)!=SQLITE_OK)error=QString::fromUtf8(sqlite3_errmsg(raw));
            if(raw)sqlite3_close(raw);
            if(!error.isEmpty()){QFile::remove(d.filePath);throw std::runtime_error(error.toStdString());}
            result.applied=true;
        }else {
            auto administration = p;
            if (isInterSystems(p.driver)) administration.advanced.initialSql.clear();
            if (p.driver==DatabaseKind::Neo4j) {
                administration.database="system";
                administration.advanced.initialSql.clear();
            }
            if (isTrinoFamily(p.driver) || p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql) administration.advanced.initialSql.clear();
            if ((p.driver==DatabaseKind::DatabricksSql || p.driver==DatabaseKind::Tdengine || p.driver==DatabaseKind::IoTDb || p.driver==DatabaseKind::CnosDb) &&
                d.kind==NamespaceKind::Database) administration.database.clear();
            if (p.driver==DatabaseKind::Tdengine || p.driver==DatabaseKind::IoTDb || p.driver==DatabaseKind::CnosDb) administration.advanced.initialSql.clear();
            if (isCqlFamily(p.driver)) administration.database.clear();
            if (isMongoFamily(p.driver)) administration.database = d.name;
            if (p.driver==DatabaseKind::BigQuery) {
                administration.database=p.database.section('.',0,0);
                administration.advanced.initialSql.clear();
            }
            if (usesPostgresDatabaseCatalogJdbc(p.driver)) administration.advanced.initialSql.clear();
            auto db=connectDatabase(administration);
            if (isInterSystems(p.driver) && d.kind==NamespaceKind::Schema)
                require(interSystemsSupportsSchemaDdl(db->serverVersion()),"显式 Schema DDL 需要 IRIS 2022.3 或更新版本。");
            if (p.driver==DatabaseKind::Kyuubi)
                require(kyuubiSparkSession(*db,administration,cancel),"当前 Kyuubi 后端不支持 Spark Schema。");
            if (usesPostgresDatabaseCatalogJdbc(p.driver))
                requirePostgresJdbcDatabase(*db,administration.database,cancel,p.driver);
            if (isMongoFamily(p.driver)) {
                const auto listed = db->execute(mongoDatabaseLookupCommand(d.name), {2, 8192, 4096}, cancel);
                if (listed.cancelled || cancel->load()) { result.cancelled = true; return result; }
                require(listed.error.isEmpty(), listed.error);
                require(!listed.truncated && listed.rows.isEmpty(), "数据库已存在，请通过集合菜单进行操作。");
            }
            if (isCqlFamily(p.driver) && d.keyspaceBaseline)
                require(readKeyspaceSettings(*db, d.name, cancel) == *d.keyspaceBaseline,
                    "键空间设置已变化，请重新读取后再保存。");
            if(cancel->load()){result.cancelled=true;return result;}
            if(usesOracleSql(p.driver)) {
                // Oracle-family DDL commits implicitly. Once CREATE succeeds, a failed
                // grant is partial success, never silently undone or retried.
                auto executed=db->execute(oracleUserSql(p.driver,d,true),{},cancel);
                result.error=executed.error;result.cancelled=executed.cancelled;
                if(!result.error.isEmpty() || result.cancelled){result.error.replace(d.password,"[redacted]");return result;}
                result.partial=true;
                if(d.grantSession) {
                    executed=db->execute("GRANT CREATE SESSION TO "+quoteIdentifier(d.name,p.driver),{},cancel);
                    result.error=executed.error;result.cancelled=executed.cancelled;
                    if(!result.error.isEmpty() || result.cancelled) {
                        result.error="用户已创建，但 CREATE SESSION 授权未完成。请刷新用户列表后处理授权，不要重复创建。\n"+result.error;
                        if(!d.password.isEmpty())result.error.replace(d.password,"[redacted]");
                        return result;
                    }
                }
                result.partial=false;result.applied=true;
            }else {
                const auto executed=db->execute(sql,{},cancel);
                result.error=p.driver==DatabaseKind::Neo4j ? neo4jWaitError(executed) : executed.error;
                result.cancelled=executed.cancelled;
                result.applied=result.error.isEmpty() && !result.cancelled;
            }
        }
    }catch(const std::exception& e){result.error=QString::fromUtf8(e.what());if(result.partial)result.error="用户已创建，后续操作未完成。请刷新核对，不要重复创建。\n"+result.error;}
    if(usesOracleSql(p.driver) && !d.password.isEmpty())result.error.replace(d.password,"[redacted]");
    return result;
}
}
