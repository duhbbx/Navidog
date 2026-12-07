#include "quesail/pgwire_export.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/result_export.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/timescale_design.hpp"

#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrlQuery>

namespace quesail {
namespace {
constexpr auto engine=DatabaseKind::TimescaleDb;
constexpr qint64 maxOutput=256*1024*1024;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString name(const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty() ||
        node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择具备完整名称的对象。");
    return quoteIdentifier(node.schema,engine) + '.' + quoteIdentifier(node.object,engine);
}
QString literal(QString value) {
    value.replace("\\","\\\\").replace("'","''");
    return "E'" + value + "'";
}

QueryResult read(Database& db,const QString& sql,const TaskContext& task,
                 const QVector<QVariant>& args={}, int limit=6000) {
    if (task.cancel->load()) fail("转储已停止。");
    const QueryLimits limits{limit,16*1024*1024,1048576};
    const auto result=args.isEmpty()?db.execute(sql,limits,task.cancel):db.executeBound(sql,args,limits,task.cancel);
    if (result.cancelled || task.cancel->load()) fail("转储已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录或数据超过完整转储上限。");
    return result;
}
struct DumpProgram {
    QString executable;
    QStringList arguments;
    QProcessEnvironment environment;
    std::shared_ptr<QTemporaryFile> passwordFile;
};

DumpProgram dumpProgram(Database& db,const ConnectionProfile& p,const TaskContext& task) {
    if (p.ssh.enabled || p.http.enabled || !p.ssl.serverName.isEmpty() ||
        !p.ssl.tlsVersions.isEmpty() || !p.ssl.ciphers.isEmpty() || !p.advanced.initialSql.isEmpty())
        fail("原生 SQL 转储需要直接连接，以及客户端能够应用的连接设置。");
    const bool yugabyte=p.driver==DatabaseKind::YugabyteDb;
    const bool polar=p.driver==DatabaseKind::PolarDbPostgres;
    const bool ivory=p.driver==DatabaseKind::IvorySql;
    const bool gbase=p.driver==DatabaseKind::GBase8c;
    const bool gsDump=usesGaussJdbc(p.driver) || gbase;
    const bool mogDb=p.driver==DatabaseKind::MogDb;
    const bool kingbase=p.driver==DatabaseKind::Kingbase;
    const bool uxdb=p.driver==DatabaseKind::UxDb;
    const bool highgo=p.driver==DatabaseKind::HighGo;
    const bool vastbase=p.driver==DatabaseKind::Vastbase;
    const bool coordinator=usesPostgresCoordinator(p.driver);
    const auto tool=yugabyte ? QString("ysql_dump") : gsDump ? QString("gs_dump") :
        kingbase ? QString("sys_dump") : uxdb ? QString("ux_dump") : vastbase ? QString("vb_dump") : QString("pg_dump");
    const auto rawVersion=read(db,"SELECT current_setting('server_version_num')::int",task,{},1).rows.value(0).value(0).toInt();
    if (rawVersion<=0) fail("无法识别底层 PostgreSQL 版本。");
    auto executable=QStandardPaths::findExecutable(tool);
    if (gsDump) {
        const auto variable=mogDb ? "QUESAIL_MOGDB_GS_DUMP" :
            gbase ? "QUESAIL_GBASE8C_GS_DUMP" :
            p.driver==DatabaseKind::GaussDb ? "QUESAIL_GAUSSDB_GS_DUMP" : "QUESAIL_OPENGAUSS_GS_DUMP";
        const auto configured=qEnvironmentVariable(variable);
        if ((hasGaussDatabaseNode(p.driver) || gbase) && configured.isEmpty())
            fail("请为 "+databaseKindName(p.driver)+" 配置官方 gs_dump 的绝对路径 "+QString::fromLatin1(variable)+"。");
        if (!configured.isEmpty()) {
            if (!QFileInfo(configured).isAbsolute() || !QFileInfo(configured).isFile() ||
                !QFileInfo(configured).isExecutable())
                fail(QString::fromLatin1(variable)+" 必须指向可执行的 gs_dump 绝对路径。");
            executable=configured;
        }
    }
    if (kingbase || uxdb) {
        const auto variable=kingbase ? "QUESAIL_KINGBASE_SYS_DUMP" : "QUESAIL_UXDB_UX_DUMP";
        const auto configured=qEnvironmentVariable(variable);
        if (!configured.isEmpty()) {
            if (!QFileInfo(configured).isAbsolute() || !QFileInfo(configured).isFile() || !QFileInfo(configured).isExecutable())
                fail(QString::fromLatin1(variable)+" 必须是厂商 "+tool+" 的可执行绝对路径。");
            executable=configured;
        }
    }
    if (highgo || vastbase || coordinator) {
        const auto variable=highgo ? "QUESAIL_HIGHGO_PG_DUMP" :
            vastbase ? "QUESAIL_VASTBASE_VB_DUMP" :
            p.driver==DatabaseKind::Cloudberry ? "QUESAIL_CLOUDBERRY_PG_DUMP" : "QUESAIL_OPENTENBASE_PG_DUMP";
        const auto configured=qEnvironmentVariable(variable);
        if (configured.isEmpty() || !QFileInfo(configured).isAbsolute() || !QFileInfo(configured).isFile() ||
            !QFileInfo(configured).isExecutable())
            fail(QString::fromLatin1(variable)+" 必须指向匹配版本的厂商 "+tool+" 的可执行绝对路径。");
        executable=configured;
    }
    if (ivory) {
        const auto configured=qEnvironmentVariable("QUESAIL_IVORYSQL_PG_DUMP");
        if (configured.isEmpty() || !QFileInfo(configured).isAbsolute() ||
            !QFileInfo(configured).isFile() || !QFileInfo(configured).isExecutable())
            fail("请将 IvorySQL 自带 pg_dump 的绝对路径配置为 QUESAIL_IVORYSQL_PG_DUMP。");
        executable=configured;
    }
    if (polar) {
        const auto configured=qEnvironmentVariable("QUESAIL_POLARDB_PG_DUMP");
        if (!configured.isEmpty()) {
            if (!QFileInfo(configured).isAbsolute() || !QFileInfo(configured).isFile() || !QFileInfo(configured).isExecutable())
                fail("QUESAIL_POLARDB_PG_DUMP 必须指向可执行的 PolarTools pg_dump 绝对路径。");
            executable=configured;
        } else {
            const auto packages=read(db,"SELECT CASE WHEN to_regclass('all_source') IS NULL THEN 0 ELSE 1 END",task,{},1);
            if (packages.rows.value(0).value(0).toInt()!=0)
                fail("Oracle 兼容模式需要 PolarTools pg_dump。请将其绝对路径配置为 QUESAIL_POLARDB_PG_DUMP。");
        }
    }
#ifdef Q_OS_MACOS
    const auto installed=QString("/opt/homebrew/opt/postgresql@%1/bin/pg_dump").arg(rawVersion/10000);
    if (!yugabyte && !polar && !ivory && !gsDump && !kingbase && !uxdb && !highgo && !vastbase && !coordinator && QFileInfo(installed).isExecutable()) executable=installed;
#endif
    if (executable.isEmpty()) fail("请在 PATH 中提供与服务器版本兼容的 "+tool+"。");
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.remove("PGSERVICE");
    environment.remove("PGSERVICEFILE");
    environment.remove("PGOPTIONS");
    environment.remove("PGHOSTADDR");
    environment.insert("PGHOST",p.advanced.socketFile.isEmpty()?p.host:p.advanced.socketFile);
    environment.insert("PGPORT",QString::number(p.port));
    environment.insert("PGUSER",p.user);
    environment.insert("PGPASSWORD",p.password);
    environment.insert("PGDATABASE",p.database);
    environment.insert("PGCONNECT_TIMEOUT",QString::number(p.advanced.connectTimeout));
    environment.insert("PGAPPNAME","Quesail SQL export");
    environment.insert("PGSSLMODE",!p.tls?"disable":p.ssl.verification==SslVerification::Identity?
        "verify-full":p.ssl.verification==SslVerification::CertificateAuthority?"verify-ca":"require");
    for (const auto& [key,value] : QVector<QPair<QString,QString>>{{"PGSSLROOTCERT",p.ssl.caFile},
             {"PGSSLCERT",p.ssl.certificateFile},{"PGSSLKEY",p.ssl.keyFile}}) {
        if (value.isEmpty()) environment.remove(key);
        else environment.insert(key,value);
    }
    if (mogDb) {
        const auto url=mogDbJdbcAddress(p);
        if (QUrl::fromPercentEncoding(url.path(QUrl::FullyEncoded).mid(1).toUtf8())!=p.database)
            fail("MogDB JDBC URL 与待转储数据库不一致。");
        const auto options=QUrlQuery(url);
        if (options.hasQueryItem("options") || options.hasQueryItem("sslfactory") ||
            options.hasQueryItem("sslhostnameverifier") || options.hasQueryItem("socketFactory"))
            fail("原生转储无法复用此 JDBC URL 的连接初始化或自定义网络设置。");
        const auto ssl=options.queryItemValue("ssl",QUrl::FullyDecoded);
        const auto sslMode=options.queryItemValue("sslmode",QUrl::FullyDecoded);
        static const QStringList modes{"disable","allow","prefer","require","verify-ca","verify-full"};
        if (!sslMode.isEmpty() && !modes.contains(sslMode))
            fail("MogDB JDBC URL 的 SSL 模式无法用于原生转储。");
        environment.insert("PGHOST",url.host());
        environment.insert("PGPORT",QString::number(url.port(5432)));
        environment.insert("PGSSLMODE",sslMode.isEmpty() ? (ssl=="true" ? "verify-full" : "prefer") : sslMode);
        for (const auto& [option,key] : QVector<QPair<QString,QString>>{
                {"sslrootcert","PGSSLROOTCERT"},{"sslcert","PGSSLCERT"},{"sslkey","PGSSLKEY"}}) {
            const auto value=options.queryItemValue(option,QUrl::FullyDecoded);
            if (!value.isEmpty()) environment.insert(key,value);
        }
    }
    std::shared_ptr<QTemporaryFile> passwordFile;
    if (kingbase || uxdb) {
        const QString prefix=kingbase ? "KINGBASE_" : "UX";
        for (auto name:{"SERVICE","SERVICEFILE","OPTIONS","HOSTADDR","PASSWORD",
                        "SSLCERT","SSLKEY","SSLROOTCERT","SSLCRL"})
            environment.remove(prefix+name);
        environment.remove("KCIREQUIRESSL");
        environment.remove("PGPASSWORD");
        environment.insert(prefix+"HOST",p.host);
        environment.insert(prefix+"PORT",QString::number(p.port));
        environment.insert(prefix+"USER",p.user);
        environment.insert(prefix+"DATABASE",p.database);
        environment.insert(prefix+"SSLMODE",environment.value("PGSSLMODE"));
        if (uxdb) environment.insert("UXCONNECT_TIMEOUT",QString::number(p.advanced.connectTimeout));
        for (const auto& [key,value] : QVector<QPair<QString,QString>>{{"SSLROOTCERT",p.ssl.caFile},
             {"SSLCERT",p.ssl.certificateFile},{"SSLKEY",p.ssl.keyFile}})
            if (!value.isEmpty()) environment.insert(prefix+key,value);
        passwordFile=std::make_shared<QTemporaryFile>();
        if (!passwordFile->open() || !passwordFile->setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner))
            fail("无法创建临时口令文件。");
        if (!p.password.isEmpty()) {
            QStringList fields{p.host,QString::number(p.port),p.database,p.user,p.password};
            for (auto& field:fields) {
                if (field.contains('\n') || field.contains('\r') || field.contains(QChar(0)))
                    fail("连接名称或口令不能包含换行或空字符。");
                field.replace("\\","\\\\").replace(":","\\:");
            }
            const auto credential=(fields.join(':')+'\n').toUtf8();
            if (passwordFile->write(credential)!=credential.size() || !passwordFile->flush())
                fail("临时口令文件写入失败。");
        }
        passwordFile->close();
        environment.insert(prefix+"PASSFILE",passwordFile->fileName());
        environment.insert("PGPASSFILE",passwordFile->fileName());
    }
    const auto aclOption = p.driver==DatabaseKind::GaussDb ? "--no-acl" : "--no-privileges";
    return {executable,{"--format=plain","--no-password","--no-owner",aclOption,"--encoding=UTF8"},environment,passwordFile};
}

using Write=std::function<void(const QByteArray&)>;

QString exportSnapshot(Database& db,const TaskContext& task) {
    const auto snapshot=read(db,"SELECT pg_catalog.pg_export_snapshot()",task,{},1).rows.value(0).value(0).toString();
    if (!QRegularExpression(R"(\A[0-9A-Fa-f-]{8,64}\z)").match(snapshot).hasMatch())
        fail("无法固定 TimescaleDB 导出快照。");
    return snapshot;
}

void run(const DumpProgram& program,const QStringList& arguments,const TaskContext& task,const Write& write) {
    QProcess process;
    process.setProcessEnvironment(program.environment);
    process.start(program.executable,program.arguments+arguments);
    if (!process.waitForStarted(5000)) fail(process.errorString());
    const auto stop=qScopeGuard([&] {
        if (process.state()!=QProcess::NotRunning) { process.kill(); process.waitForFinished(3000); }
    });
    QByteArray diagnostic;
    const auto drain=[&] {
        while (process.bytesAvailable()>0) write(process.read(64*1024));
        diagnostic=(diagnostic+process.readAllStandardError()).right(64*1024);
    };
    while (process.state()!=QProcess::NotRunning) {
        if (task.cancel->load()) fail("转储已停止。");
        process.waitForReadyRead(100);
        drain();
    }
    drain();
    if (process.exitStatus()!=QProcess::NormalExit || process.exitCode()!=0)
        fail(QFileInfo(program.executable).fileName()+" 执行失败。\n"+QString::fromUtf8(diagnostic));
}

void writeHypertableData(Database& db,const CatalogNode& node,const TaskContext& task,const Write& write) {
    const auto fields=read(db,"SELECT a.attname, a.attidentity::text, "
        "COALESCE(pg_catalog.array_position(i.indkey::smallint[],a.attnum)-pg_catalog.array_lower(i.indkey::smallint[],1)+1,0) "
        "FROM pg_catalog.pg_attribute a LEFT JOIN pg_catalog.pg_index i ON i.indrelid=a.attrelid AND i.indisprimary AND i.indisvalid "
        "WHERE a.attrelid=pg_catalog.to_regclass($1) AND a.attnum>0 AND NOT a.attisdropped "
        "AND a.attgenerated='' ORDER BY a.attnum",task,{name(node)});
    QStringList columns, originals;
    QMap<int,QString> key;
    bool identity=false;
    for (const auto& row:fields.rows) {
        const auto column=row.value(0).toString();
        if (column.isEmpty()) fail("超表字段目录不完整。");
        const auto identifier=quoteIdentifier(column,engine);
        originals << column;
        columns << identifier;
        identity |= row.value(1).toString()=="a";
        if (row.value(2).toInt()>0) key.insert(row.value(2).toInt(),identifier);
    }
    if (columns.isEmpty()) fail("未能读取超表可写字段。");
    const auto select="SELECT "+columns.join(", ")+" FROM "+name(node);
    const auto emitRows=[&](const QueryResult& data) {
        if (data.columns!=originals) fail("超表字段在转储期间发生变化。");
        write(exportInsertRows(data,engine,node.schema,node.object,task.cancel,identity));
    };
    if (key.isEmpty()) {
        emitRows(read(db,select,task,{},50000));
        return;
    }
    const QStringList order=key.values();
    constexpr int pageSize=256;
    for (qint64 offset=0;;offset+=pageSize) {
        const auto data=read(db,select+" ORDER BY "+order.join(", ")+
            QString(" LIMIT %1 OFFSET %2").arg(pageSize).arg(offset),task,{},pageSize);
        emitRows(data);
        if (data.rows.size()<pageSize) break;
    }
}

void scopedDump(Database& db,const DumpProgram& program,const CatalogNode& scope,
                const TaskContext& task,const Write& write,bool withData) {
    const bool schema=scope.kind=="schema";
    if ((!schema && scope.kind!="table") || scope.schema.isEmpty()) fail("请选择 TimescaleDB 用户 Schema 或表。");
    bool active=true;
    const auto finish=qScopeGuard([&] {
        if (active) {
            try { db.execute("ROLLBACK",{},cancellation()); }
            catch (...) {}
        }
    });
    read(db,"BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY",task);
    read(db,"SET LOCAL DateStyle TO 'ISO, YMD'",task);
    read(db,"SET LOCAL IntervalStyle TO 'postgres'",task);
    // Match pg_dump's empty search path so view definitions qualify user objects.
    read(db,"SET LOCAL search_path TO ''",task);

    QStringList options{"--snapshot",exportSnapshot(db,task)};
    if (schema) options << "--schema" << quoteIdentifier(scope.schema,engine);
    else options << "--table" << name(scope);
    auto hyperQuery=QString("SELECT hypertable_schema,hypertable_name FROM timescaledb_information.hypertables WHERE hypertable_schema=$1");
    QVector<QVariant> args{scope.schema};
    if (!schema) { hyperQuery+=" AND hypertable_name=$2"; args << scope.object; }
    const auto names=read(db,hyperQuery+" ORDER BY hypertable_name",task,args,512);
    QVector<QPair<CatalogNode,TimescaleHypertable>> tables;
    QStringList dataExclusions;
    for (const auto& row:names.rows) {
        auto node=scope;
        node.schema=row.value(0).toString();
        node.name=node.object=row.value(1).toString();
        node.kind="table";
        auto info=readTimescaleHypertable(db,node,task.cancel);
        if (!info.exists) fail("超表目录在转储期间变化。");
        tables.append({node,std::move(info)});
        dataExclusions << "--exclude-table-data" << name(node);
    }
    QVector<SourceDefinition> aggregates;
    if (schema) {
        const auto chunks=read(db,"SELECT chunk_name FROM timescaledb_information.chunks WHERE chunk_schema=$1 "
            "ORDER BY chunk_name",task,{scope.schema},2048);
        for (const auto& row:chunks.rows)
            options << "--exclude-table" << (quoteIdentifier(scope.schema,engine)+'.'+quoteIdentifier(row.value(0).toString(),engine));
        // A scoped script recreates the aggregate definitions from source data.
        // Native full backups retain their historical materializations and jobs.
        const auto catalog=read(db,"SELECT view_name FROM timescaledb_information.continuous_aggregates "
            "WHERE view_schema=$1 ORDER BY view_name",task,{scope.schema},256);
        for (const auto& row:catalog.rows) {
            auto node=scope;
            node.kind="materializedView";
            node.name=node.object=row.value(0).toString();
            const auto aggregate=readTimescaleContinuousAggregate(db,node,task.cancel);
            if (!aggregate) fail("连续聚合目录在转储期间变化。");
            options << "--exclude-table" << name(node);
            aggregates << *aggregate;
        }
        // Objects outside the aggregate set must be prepared before its definition.
        // A dependent user view would break that order, so do not publish a broken script.
        if (!aggregates.isEmpty()) {
            const auto blocked=read(db,"SELECT DISTINCT v.relname FROM timescaledb_information.continuous_aggregates a "
                "JOIN pg_catalog.pg_namespace n ON n.nspname=a.view_schema "
                "JOIN pg_catalog.pg_class c ON c.relnamespace=n.oid AND c.relname=a.view_name "
                "JOIN pg_catalog.pg_depend d ON d.refobjid=c.oid AND d.refclassid='pg_catalog.pg_class'::regclass "
                "JOIN pg_catalog.pg_rewrite r ON r.oid=d.objid AND d.classid='pg_catalog.pg_rewrite'::regclass "
                "JOIN pg_catalog.pg_class v ON v.oid=r.ev_class JOIN pg_catalog.pg_namespace s ON s.oid=v.relnamespace "
                "WHERE a.view_schema=$1 AND v.oid<>c.oid AND s.nspname=$1 AND s.nspname NOT LIKE '_timescaledb_%'",
                task,{scope.schema},512);
            if (!blocked.rows.isEmpty()) fail("Schema 中包含依赖连续聚合的视图，请使用整库原生转储以保留依赖。");
        }
    }
    write("-- Quesail TimescaleDB scoped SQL export. Install the same extension in the target database.\n"
          "-- Restore with psql -X -v ON_ERROR_STOP=1. Prepare referenced schemas and tablespaces.\n"
          "-- Continuous aggregate definitions are recreated with no materialized data. Full database dumps retain history and jobs.\n\n");
    run(program,options+QStringList{"--section=pre-data"},task,write);
    for (const auto& [node,info]:tables) {
        auto commands=timescalePartitionSql(node,info.dimensions,info.extensionSchema);
        for (const auto& space:info.tablespaces)
            commands << "SELECT " + quoteIdentifier(info.extensionSchema,engine) + ".attach_tablespace(" +
                literal(space)+", "+literal(name(node))+"::regclass,true)";
        write((commands.join(";\n")+";\n\n").toUtf8());
    }
    if (withData) {
        run(program,options+dataExclusions+QStringList{"--section=data"},task,write);
        write("SET DateStyle TO 'ISO, YMD';\nSET IntervalStyle TO 'postgres';\n");
        for (const auto& table:tables) {
            if (task.report) task.report({0,0,TaskUnit::Rows,"正在转储超表 "+table.first.object});
            writeHypertableData(db,table.first,task,write);
        }
    }
    QSet<QString> remaining;
    for (const auto& aggregate:aggregates) remaining.insert(name(aggregate.node));
    while (!remaining.isEmpty()) {
        const auto before=remaining.size();
        for (const auto& aggregate:aggregates) {
            const auto own=name(aggregate.node);
            if (!remaining.contains(own)) continue;
            CatalogNode source;
            source.schema=aggregate.creationContext.value("timescaleSourceSchema").toString();
            source.object=aggregate.creationContext.value("timescaleSourceName").toString();
            if (!source.schema.isEmpty() && !source.object.isEmpty() && remaining.contains(name(source))) continue;
            write((aggregate.sql+"\n\n").toUtf8());
            remaining.remove(own);
        }
        if (remaining.size()==before) fail("无法确定连续聚合的依赖顺序。");
    }
    run(program,options+QStringList{"--section=post-data"},task,write);
    read(db,"ROLLBACK",task);
    active=false;
}
}

QStringList pgwireDumpArguments(DatabaseKind driver,const CatalogNode& scope,bool withData) {
    if (isSystemCatalogNode(driver,scope)) fail("请选择用户对象。");
    QStringList options;
    if (driver==DatabaseKind::Cloudberry) options << "--gp-syntax";
    if ((scope.kind=="schema" || scope.kind=="table") && !usesGaussCatalog(driver))
        options << "--strict-names";
    if (scope.kind=="schema" && !scope.schema.isEmpty())
        options << "--schema" << quoteIdentifier(scope.schema,DatabaseKind::PostgreSQL);
    else if (scope.kind=="table" && !scope.schema.isEmpty() && !scope.object.isEmpty())
        options << "--table" << name(scope);
    else if (scope.kind=="database") {
        if (driver!=DatabaseKind::GaussDb && driver!=DatabaseKind::Doltgres) options << "--create";
    } else fail("请选择数据库、Schema 或表。");
    if (!withData) options << "--schema-only";
    return options;
}

QString exportPgwireSql(const ConnectionProfile& profile,const CatalogNode& scope,const QString& destination,
                        const TaskContext& task,bool withData) {
    try {
        const bool ysql=profile.driver==DatabaseKind::YugabyteDb;
        const bool ivory=profile.driver==DatabaseKind::IvorySql;
        const bool gsDump=usesGaussJdbc(profile.driver) || profile.driver==DatabaseKind::GBase8c;
        const bool renamedCatalog=usesRenamedPostgresCatalog(profile.driver);
        const bool vastbase=profile.driver==DatabaseKind::Vastbase;
        const bool doltgres=profile.driver==DatabaseKind::Doltgres;
        const bool coordinator=usesPostgresCoordinator(profile.driver);
        if ((!ysql && !ivory && !gsDump && !renamedCatalog && !vastbase && !doltgres && !coordinator && profile.driver!=DatabaseKind::HighGo && profile.driver!=DatabaseKind::PolarDbPostgres) ||
            destination.isEmpty() || QFileInfo::exists(destination))
            fail("请选择用户对象及尚未存在的输出文件。");
        auto args=pgwireDumpArguments(profile.driver,scope,withData);
        if (!ysql && profile.driver!=DatabaseKind::GaussDb) args << "--column-inserts";
        auto target=scopeDatabase(profile,scope);
        if (hasGaussDatabaseNode(target.driver) || renamedCatalog || usesGaussWireCatalog(target.driver) || coordinator || doltgres) target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        if (hasGaussDatabaseNode(target.driver) || renamedCatalog || usesGaussWireCatalog(target.driver) || coordinator)
            target.database=requirePostgresJdbcDatabase(*db,scope.database,task.cancel,target.driver);
        if (usesGaussCatalog(profile.driver) && scope.kind!="database") {
            const QString schemaFilter=usesPostgresJdbcBindings(profile.driver) ? "?" : "$1";
            const QString tableFilter=usesPostgresJdbcBindings(profile.driver) ? "?" : "$2";
            const auto found=scope.kind=="schema" ?
                read(*db,"SELECT nspname FROM pg_catalog.pg_namespace WHERE nspname="+schemaFilter,task,{scope.schema},2) :
                read(*db,"SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
                    "ON n.oid=c.relnamespace WHERE n.nspname="+schemaFilter+" AND c.relname="+tableFilter+" AND c.relkind='r'",
                    task,{scope.schema,scope.object},2);
            if (found.rows.size()!=1) fail("转储对象已变化，请刷新目录。");
        }
        const auto program=dumpProgram(*db,target,task);
        db.reset();
        QTemporaryFile file(QFileInfo(destination).absolutePath()+"/.quesail-pgwire-export-XXXXXX");
        if (!file.open()) fail(file.errorString());
        file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        const Write write=[&](const QByteArray& data) {
            if (task.cancel->load()) fail("转储已停止。");
            if (file.pos()+data.size()>maxOutput) fail("导出超过 256 MiB，请按 Schema 分批处理。");
            if (file.write(data)!=data.size()) fail(file.errorString());
            if (task.report) task.report({file.pos(),0,TaskUnit::Bytes,"正在读取原生 SQL 转储"});
        };
        if (doltgres) {
            write("-- Quesail DoltgreSQL logical export of the selected database revision. Create the target database before restoring with psql.\n\n");
        } else if (renamedCatalog || profile.driver==DatabaseKind::HighGo || vastbase || coordinator) {
            const auto client=profile.driver==DatabaseKind::Kingbase ? QString("ksql") :
                profile.driver==DatabaseKind::UxDb ? QString("uxsql") : vastbase ? QString("vsql") : QString("psql");
            write(("-- Quesail "+databaseKindName(profile.driver)+" logical export. Restore with the matching "+client+
                " client.\n-- Review cross-schema dependencies before restoring.\n\n").toUtf8());
        } else if (gsDump) {
            const auto header = "-- Quesail " + databaseKindName(profile.driver) +
                " logical export. Restore with the matching gsql client.\n"
                "-- Review cross-schema dependencies before restoring.\n\n";
            write(header.toUtf8());
        } else {
            write(ysql
                ? "-- Quesail YSQL logical export. Create referenced tablespaces before restoring.\n"
                  "-- Restore through the matching ysqlsh client with ON_ERROR_STOP enabled.\n\n"
                : ivory
                ? "-- Quesail IvorySQL logical export. Restore with the matching IvorySQL psql client.\n"
                  "-- Review cross-schema dependencies and enable ON_ERROR_STOP before restoring.\n\n"
                : "-- Quesail PolarDB logical export. Review cross-schema dependencies before restoring.\n"
                  "-- Restore using a compatible psql client with ON_ERROR_STOP enabled.\n\n");
        }
        run(program,args,task,write);
        if (!file.flush()) fail(file.errorString());
        file.close();
        if (task.cancel->load()) fail("转储已停止。");
        if (!file.rename(destination)) fail(file.errorString());
        file.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString exportTimescaleSql(const ConnectionProfile& profile,const CatalogNode& scope,const QString& destination,
                            const TaskContext& task,bool withData) {
    try {
        if (profile.driver!=engine || isSystemCatalogNode(engine,scope) || destination.isEmpty() || QFileInfo::exists(destination))
            fail("请选择 TimescaleDB 用户对象，以及尚未存在的输出文件。");
        auto target=scopeDatabase(profile,scope);
        target.advanced.initialSql.clear();
        if (profile.ssh.enabled || profile.http.enabled || !profile.advanced.initialSql.isEmpty())
            fail("TimescaleDB 逻辑转储使用直接连接和 pg_dump。");
        auto db=connectDatabase(target);
        const auto program=dumpProgram(*db,target,task);
        const auto extension=timescaleExtensionSchema(*db,task.cancel);
        QTemporaryFile staging(QFileInfo(destination).absolutePath()+"/.quesail-timescale-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        const Write write=[&](const QByteArray& bytes) {
            if (task.cancel->load()) fail("转储已停止。");
            if (staging.pos()+bytes.size()>maxOutput) fail("导出超过 256 MiB，请按 Schema 分批处理。");
            if (staging.write(bytes)!=bytes.size()) fail(staging.errorString());
        };
        if (scope.kind=="database") {
            write(QString("-- Quesail TimescaleDB database SQL export.\n"
                "-- Install the matching extension in a clean database before restoring.\n"
                "-- Execute SELECT %1.timescaledb_pre_restore() on the target, then run this file.\n"
                "-- After a successful restore execute SELECT %1.timescaledb_post_restore().\n\n")
                .arg(quoteIdentifier(extension,engine)).toUtf8());
            QStringList options;
            if (!withData) {
                read(*db,"BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY",task);
                options << "--snapshot" << exportSnapshot(*db,task);
                const auto tables=read(*db,"SELECT n.nspname,c.relname FROM pg_catalog.pg_class c "
                    "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN ('r','p','m','S') "
                    "AND n.nspname NOT IN ('pg_catalog','information_schema') AND left(n.nspname,3)<>'pg_' "
                    "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_extension e WHERE c.oid=ANY(e.extconfig)) "
                    "ORDER BY n.nspname,c.relname",task,{},2048);
                for (const auto& row:tables.rows)
                    options << "--exclude-table-data" << (quoteIdentifier(row.value(0).toString(),engine)+'.'+
                                                           quoteIdentifier(row.value(1).toString(),engine));
            }
            run(program,options,task,write);
        } else scopedDump(*db,program,scope,task,write,withData);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("转储已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}
}
