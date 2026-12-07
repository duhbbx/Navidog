#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/hana.hpp"
#include "quesail/neo4j.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/cockroach_schema_export.hpp"
#include "quesail/operation_timing.hpp"
#include "main_window.hpp"
#include "export_paths.hpp"
#include "components.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/duckdb_schema_export.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/db2_schema_export.hpp"
#include "quesail/dolt_database_export.hpp"
#include "quesail/oceanbase_dump.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/clickhouse_database_export.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonDocument>
#include <QHostAddress>
#include <QRegularExpression>
#include <QUrl>
#include "message_dialog.hpp"
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <algorithm>
#include <sqlite3.h>

namespace {
using quesail::DatabaseKind;
constexpr auto scheduleKey = "quick-backup-schedule";

bool usesPostgresBackup(DatabaseKind driver) {
    return driver==DatabaseKind::PostgreSQL || driver==DatabaseKind::CustomPostgres;
}

QString copySqliteDatabase(const QString& source, const QString& destination, const quesail::TaskContext& task) {
    if (!QFileInfo(source).isFile()) return "源 SQLite 数据库文件不存在";
    if (QFileInfo::exists(destination)) return "目标文件已存在，请选择一个新文件名";
    const QFileInfo output(destination);
    QTemporaryFile temporary(QDir(output.absolutePath()).filePath(".quesail-backup-XXXXXX"));
    if (!temporary.open()) return temporary.errorString();
    temporary.close();
    using Handle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
    sqlite3* raw = nullptr;
    const int sourceStatus = sqlite3_open_v2(source.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY, nullptr);
    Handle input(raw, &sqlite3_close);
    if (sourceStatus != SQLITE_OK) return raw ? QString::fromUtf8(sqlite3_errmsg(raw)) : "无法读取 SQLite 文件";
    raw = nullptr;
    const int targetStatus = sqlite3_open_v2(temporary.fileName().toUtf8().constData(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    Handle target(raw, &sqlite3_close);
    if (targetStatus != SQLITE_OK) return raw ? QString::fromUtf8(sqlite3_errmsg(raw)) : "无法写入 SQLite 文件";
    auto* backup = sqlite3_backup_init(target.get(), "main", input.get(), "main");
    if (!backup) return QString::fromUtf8(sqlite3_errmsg(target.get()));
    QElapsedTimer busy;
    int result = SQLITE_OK;
    while (result == SQLITE_OK || result == SQLITE_BUSY || result == SQLITE_LOCKED) {
        if (task.cancel->load()) {
            sqlite3_backup_finish(backup);
            return "备份或恢复已停止";
        }
        result = sqlite3_backup_step(backup, 128);
        const auto pages = sqlite3_backup_pagecount(backup);
        task.report({pages - sqlite3_backup_remaining(backup), pages, quesail::TaskUnit::Pages, "正在复制数据库"});
        if (result == SQLITE_BUSY || result == SQLITE_LOCKED) {
            if (!busy.isValid()) busy.start();
            if (busy.elapsed() >= 5000) break;
            QThread::msleep(40);
        } else busy.invalidate();
    }
    const auto finish = sqlite3_backup_finish(backup);
    if (result != SQLITE_DONE) return QString::fromUtf8(sqlite3_errstr(result));
    if (finish != SQLITE_OK) return QString::fromUtf8(sqlite3_errstr(finish));
    target.reset();
    input.reset();
    if (task.cancel->load()) return "任务已停止";
    if (!temporary.rename(output.absoluteFilePath()))
        return "无法保存备份。请检查写入权限以及目标是否已存在。";
    temporary.setAutoRemove(false);
    return {};
}

QString backupClient(const QString& tool) {
    auto path = QStandardPaths::findExecutable(tool);
#ifdef Q_OS_MACOS
    if (path.isEmpty()) path = QStandardPaths::findExecutable(tool, {"/opt/homebrew/bin", "/usr/local/bin"});
#endif
    return path;
}

QString runBackupClient(const QString& executable, const QStringList& arguments,
                         const QProcessEnvironment& environment, QTemporaryFile* output, const quesail::TaskContext& task) {
    if (executable.isEmpty()) return "找不到数据库官方客户端工具";
    QProcess process;
    process.setProcessEnvironment(environment);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(executable, arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(5000)) return process.errorString();
    QByteArray diagnostics;
    const auto drain = [&] {
        diagnostics = (diagnostics + process.readAllStandardError()).right(16384);
        while (process.bytesAvailable() > 0) {
            const auto bytes = process.read(64 * 1024);
            if (output && output->write(bytes) != bytes.size()) return false;
        }
        if (output) task.report({output->pos(), 0, quesail::TaskUnit::Bytes, "正在写入备份或转储文件"});
        return true;
    };
    while (process.state() != QProcess::NotRunning) {
        if (task.cancel->load() || !drain()) {
            process.kill();
            process.waitForFinished(3000);
            return task.cancel->load() ? "任务已停止" : output->errorString();
        }
        process.waitForReadyRead(100);
    }
    if (!drain()) return output->errorString();
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return diagnostics.isEmpty() ? QString("客户端退出代码 %1").arg(process.exitCode())
                                     : QString::fromUtf8(diagnostics).trimmed();
    return {};
}

QString exportMongoArchive(const quesail::ConnectionProfile& profile, const QString& destination,
                           const quesail::TaskContext& task) {
    if (task.cancel->load()) return "任务已停止";
    if (profile.database.isEmpty() || quesail::isSystemMongoDatabase(profile.database) || QFileInfo::exists(destination))
        return "请选择用户数据库及尚未存在的归档文件。";
    if (profile.ssh.enabled || profile.http.enabled || !profile.ssl.serverName.isEmpty() ||
        !profile.ssl.certificateFile.isEmpty() || !profile.ssl.keyFile.isEmpty())
        return "BSON 转储需要 mongodump 能使用的直接连接。";
    auto host=profile.host;
    if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
    if (QHostAddress(host).protocol()==QAbstractSocket::IPv6Protocol && !host.contains('%'))
        host='['+host+']';
    else if (!QRegularExpression(R"(\A[A-Za-z0-9_.-]+\z)").match(host).hasMatch())
        return "MongoDB 主机名或地址无效。";

    const auto program=backupClient("mongodump");
    if (program.isEmpty()) return "未找到 MongoDB Database Tools 的 mongodump。";
    const auto encode=[](const QString& text) { return QString::fromLatin1(QUrl::toPercentEncoding(text)); };
    auto uri=QString("mongodb://");
    if (!profile.user.isEmpty())
        uri+=encode(profile.user)+':'+encode(profile.password)+'@';
    uri+=host+':'+QString::number(profile.port)+"/?tls="+(profile.tls?"true":"false");
    if (profile.driver==DatabaseKind::DocumentDb) uri+="&retryWrites=false";
    if (!profile.user.isEmpty())
        uri+="&authSource="+encode(profile.mongoAuthDatabase.isEmpty()?"admin":profile.mongoAuthDatabase);

    QTemporaryFile secrets(QDir::tempPath()+"/quesail-mongodump-XXXXXX");
    if (!secrets.open() || !secrets.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner))
        return "无法为 mongodump 创建私有配置。";
    const auto config=QJsonDocument(QJsonObject{{"uri",uri}}).toJson(QJsonDocument::Compact);
    if (secrets.write(config)!=config.size() || !secrets.flush())
        return "无法写入 mongodump 的私有配置。";
    secrets.close();

    QTemporaryFile output(QFileInfo(destination).absolutePath()+"/.quesail-bson-export-XXXXXX");
    if (!output.open()) return output.errorString();
    QStringList args{"--config="+secrets.fileName(),"--db="+profile.database,"--archive","--gzip"};
    if (profile.tls && !profile.ssl.caFile.isEmpty()) args<<"--sslCAFile="+profile.ssl.caFile;
    auto error=runBackupClient(program,args,QProcessEnvironment::systemEnvironment(),&output,task);
    if (!error.isEmpty()) {
        error.replace(uri,"mongodb://[已隐藏]");
        if (!profile.password.isEmpty()) {
            error.replace(encode(profile.password),"[已隐藏]");
            error.replace(profile.password,"[已隐藏]");
        }
        return error;
    }
    if (task.cancel->load()) return "任务已停止";
    if (output.pos()<2 || !output.flush()) return "MongoDB 归档为空或无法写入。";
    output.close();
    if (!output.rename(destination)) return output.errorString();
    output.setAutoRemove(false);
    return {};
}

QString pgConnectionArgument(QString database) {
    database.replace("\\", "\\\\").replace("'", "\\'");
    return "dbname='" + database + "'";
}

QProcessEnvironment pgEnvironment(const quesail::ConnectionProfile& profile) {
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto* key : {"PGSERVICE", "PGSERVICEFILE", "PGOPTIONS", "PGHOSTADDR", "PGSSLSNI", "PGSSLNEGOTIATION"})
        env.remove(key);
    env.insert("PGGSSENCMODE", "disable");
    env.insert("PGPASSWORD", profile.password);
    env.insert("PGHOST", profile.advanced.socketFile.isEmpty() ? profile.host : profile.advanced.socketFile);
    env.insert("PGPORT", QString::number(profile.port));
    env.insert("PGUSER", profile.user);
    env.insert("PGCONNECT_TIMEOUT", QString::number(profile.advanced.connectTimeout));
    env.insert("PGAPPNAME", "Quesail backup");
    env.insert("PGSSLMODE", !profile.tls ? "disable" :
        profile.ssl.verification == quesail::SslVerification::Identity ? "verify-full" :
        profile.ssl.verification == quesail::SslVerification::CertificateAuthority ? "verify-ca" : "require");
    for (const auto& pair : {std::pair<QString, QString>{"PGSSLROOTCERT", profile.ssl.caFile},
                            {"PGSSLCERT", profile.ssl.certificateFile}, {"PGSSLKEY", profile.ssl.keyFile}}) {
        if (pair.second.isEmpty()) env.remove(pair.first);
        else env.insert(pair.first, pair.second);
    }
    return env;
}

QString mysqlOption(QString text) {
    text.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t");
    return "\"" + text + "\"";
}

QString exportServerDatabase(const quesail::ConnectionProfile& profile, const QString& destination,
                             const quesail::TaskContext& task, bool plain = false, bool withData = true, const QString& schema = {}) {
    if (QFileInfo::exists(destination)) return "备份目标已存在，请选择一个新文件名";
    QTemporaryFile output(QDir(QFileInfo(destination).absolutePath()).filePath(".quesail-backup-XXXXXX"));
    if (!output.open()) return output.errorString();
    QString result;
    if (profile.driver == DatabaseKind::SQLite) {
        result = runBackupClient(backupClient("sqlite3"),
            {"-batch", "-bail", "-readonly", "-init", QProcess::nullDevice(),
             QFileInfo(profile.database).absoluteFilePath(), withData ? ".dump" : ".schema --nosys"},
            QProcessEnvironment::systemEnvironment(), &output, task);
    } else if (usesPostgresBackup(profile.driver)) {
        QStringList args{plain ? "--format=plain" : "--format=custom", "--no-password",
                         "--dbname", pgConnectionArgument(profile.database)};
        if (plain) {
            args << "--no-owner" << "--no-privileges";
            args << (withData ? "--inserts" : "--schema-only");
            if (!schema.isEmpty())
                args << "--schema" << quesail::quoteIdentifier(schema, profile.driver);
        }
        result = runBackupClient(backupClient("pg_dump"), args, pgEnvironment(profile), &output, task);
    } else {
        // Use a per-run owner-only file so the password stays out of command arguments.
        QTemporaryFile options;
        if (!options.open()) return options.errorString();
        const bool maria = profile.driver == DatabaseKind::MariaDB;
        const bool oceanBase = profile.driver == DatabaseKind::OceanBase;
        quesail::OceanBaseDumpObjects oceanBaseObjects;
        if (oceanBase) {
            try {
                auto db = quesail::connectDatabase(profile);
                oceanBaseObjects = quesail::readOceanBaseDumpObjects(*db, profile, task.cancel);
            } catch (const std::exception& error) {
                return QString::fromUtf8(error.what());
            }
        }
        const auto mode = !profile.tls ? "DISABLED" :
            profile.ssl.verification == quesail::SslVerification::Identity ? "VERIFY_IDENTITY" :
            profile.ssl.verification == quesail::SslVerification::CertificateAuthority ? "VERIFY_CA" : "REQUIRED";
        auto settings = QString("[client]\nhost=%1\nuser=%2\nport=%3\npassword=%4\n")
            .arg(mysqlOption(profile.host), mysqlOption(profile.user), QString::number(profile.port),
                 mysqlOption(profile.password));
        if (!maria) settings += "ssl-mode=" + QString::fromLatin1(mode) + "\n";
        const auto settingsBytes = settings.toUtf8();
        if (options.write(settingsBytes) != settingsBytes.size() || !options.flush()) return options.errorString();
        options.close();
        QStringList args{"--defaults-file=" + options.fileName()};
        if (!maria) args << "--no-login-paths";
        else {
            args << (profile.tls ? "--ssl" : "--skip-ssl");
            if (profile.tls && profile.ssl.verification != quesail::SslVerification::Encryption)
                args << "--ssl-verify-server-cert";
        }
        if (profile.advanced.socketFile.isEmpty()) args << "--protocol=TCP";
        else args << "--protocol=SOCKET" << "--socket=" + profile.advanced.socketFile;
        if (profile.tls) {
            if (!profile.ssl.caFile.isEmpty()) args << "--ssl-ca=" + profile.ssl.caFile;
            if (!profile.ssl.certificateFile.isEmpty()) args << "--ssl-cert=" + profile.ssl.certificateFile;
            if (!profile.ssl.keyFile.isEmpty()) args << "--ssl-key=" + profile.ssl.keyFile;
            if (!profile.ssl.tlsVersions.isEmpty()) args << "--tls-version=" + profile.ssl.tlsVersions;
            if (!profile.ssl.ciphers.isEmpty()) args << "--ssl-cipher=" + profile.ssl.ciphers;
        }
        args << "--single-transaction" << "--quick" << "--no-tablespaces" << "--skip-add-drop-table" << "--hex-blob";
        if (profile.driver == DatabaseKind::TdSql)
            args << "--complete-insert" << "--column-statistics=0" << "--skip-lock-tables" << "--skip-add-locks"
                 << "--skip-triggers";
        else if (oceanBase) {
            args << "--column-statistics=0" << "--skip-lock-tables" << "--skip-add-locks"
                 << "--routines" << "--triggers" << "--skip-add-drop-trigger"
                 << (oceanBaseObjects.events ? "--events" : "--skip-events");
            for (const auto& table : oceanBaseObjects.ignoredTables)
                args << "--ignore-table=" + table;
        } else if (profile.driver == DatabaseKind::GoldenDb)
            args << "--complete-insert" << "--column-statistics=0" << "--skip-lock-tables" << "--skip-add-locks"
                 << "--routines" << "--triggers" << "--skip-add-drop-trigger";
        else
            args << "--events" << "--routines" << "--triggers" << "--skip-add-drop-trigger";
        if (!maria) args << "--set-gtid-purged=OFF";
        if (!withData) args << "--no-data";
        args << "--" << profile.database;
        auto env = QProcessEnvironment::systemEnvironment();
        env.remove("MYSQL_PWD");
        result = runBackupClient(backupClient(maria ? "mariadb-dump" : "mysqldump"), args, env, &output, task);
        if (result.isEmpty() && !oceanBaseObjects.definitions.isEmpty() &&
            output.write(oceanBaseObjects.definitions) != oceanBaseObjects.definitions.size())
            return output.errorString();
    }
    if (!result.isEmpty()) return result;
    if (!output.flush() || output.size() == 0) return "备份文件为空或无法写入";
    output.close();
    if (task.cancel->load()) return "任务已停止";
    if (!output.rename(QFileInfo(destination).absoluteFilePath())) return output.errorString();
    output.setAutoRemove(false);
    return {};
}

QString restorePostgres(const quesail::ConnectionProfile& profile, const QString& archive,
                        const quesail::TaskContext& task) {
    auto catalog = quesail::connectDatabase(profile);
    const auto check = catalog->execute(
        "SELECT 1 FROM pg_catalog.pg_namespace WHERE nspname NOT IN ('public','information_schema') "
        "AND left(nspname, 3) <> 'pg_' "
        "UNION ALL SELECT 1 FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname='public' "
        "UNION ALL SELECT 1 FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
        "WHERE n.nspname='public' "
        "UNION ALL SELECT 1 FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace "
        "WHERE n.nspname='public' "
        "UNION ALL SELECT 1 FROM pg_catalog.pg_extension WHERE extname <> 'plpgsql' LIMIT 1", {}, quesail::cancellation());
    if (!check.error.isEmpty()) return check.error;
    if (!check.rows.isEmpty()) return "请先新建一个空 PostgreSQL 数据库作为恢复目标";
    catalog.reset();
    if (task.cancel->load()) return "任务已停止";
    task.report({0, 0, quesail::TaskUnit::Items, "正在恢复 PostgreSQL 数据库"});
    return runBackupClient(backupClient("pg_restore"),
        {"--no-password", "--single-transaction", "--no-owner", "--no-privileges",
         "--dbname", pgConnectionArgument(profile.database), "--", archive}, pgEnvironment(profile), nullptr, task);
}
}

void MainWindow::dumpDatabaseSql(const QString& id, const quesail::CatalogNode& node, bool withData) {
    if (!quickBackup_.isEmpty()) { status_->setText("已有一项备份或转储正在运行"); return; }
    auto target = databaseToolProfile(id, node);
    if (!target || !quesail::supportsDatabaseSqlDump(target->driver, node.kind == "schema", withData)) return;
    if (quesail::isMongoFamily(target->driver)) {
        if (quesail::isSystemMongoDatabase(target->database)) return;
        const auto destination=quesail::ui::chooseExportFile(this,"导出 MongoDB BSON 归档",
            quesail::ui::exportContext(*target,node.database), "MongoDB 归档",
            "MongoDB BSON 归档 (*.archive.gz)",nullptr,QFileDialog::DontConfirmOverwrite);
        if (!destination.isEmpty())
            startBackupOperation([profile=*target,destination](const quesail::TaskContext& task) {
                return exportMongoArchive(profile,destination,task);
            },"导出 MongoDB BSON 归档",destination,false,target->id+"/"+target->database);
        return;
    }
    if (target->driver==DatabaseKind::Neo4j) {
        if (node.database=="system") return;
        const auto destination=quesail::ui::chooseExportFile(this,"导出 Neo4j 图结构",
            quesail::ui::exportContext(*target,node.database),"Cypher 文件 (*.cypher)",
            "Cypher 文件 (*.cypher)",nullptr,QFileDialog::DontConfirmOverwrite);
        if (!destination.isEmpty())
            startBackupOperation([profile=*target,node,destination](const quesail::TaskContext& task) {
                return quesail::exportNeo4jStructure(profile,node,destination,task);
            },"导出 Neo4j 图结构",destination,false,target->id+"/"+target->database);
        return;
    }
    if (target->driver==DatabaseKind::CnosDb) {
        if (quesail::isSystemCatalogNode(target->driver,node)) return;
        const QString title=withData?"导出 CnosDB 结构和数据":"导出 CnosDB 结构";
        const auto path=quesail::ui::chooseExportFile(this,title,
            quesail::ui::exportContext(*target,node.database),"CnosDB SQL","SQL 文件 (*.sql)",
            nullptr,QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            startBackupOperation([profile=*target,node,path,withData](const quesail::TaskContext& task) {
                return quesail::exportCnosDbSql(profile,node,path,task,withData);
            },title,path,false,target->id+"/"+node.database);
        return;
    }
    if (target->driver==DatabaseKind::IoTDb) {
        if (quesail::isSystemCatalogNode(target->driver,node)) return;
        const QString title=withData?"导出 IoTDB 结构和数据":"导出 IoTDB 结构";
        const auto path=quesail::ui::chooseExportFile(this,title,
            quesail::ui::exportContext(*target,node.database),"IoTDB SQL","SQL 文件 (*.sql)",
            nullptr,QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            startBackupOperation([profile=*target,node,path,withData](const quesail::TaskContext& task) {
                return quesail::exportIoTDbSql(profile,node,path,task,withData);
            },title,path,false,target->id+"/"+node.database);
        return;
    }
    if (target->driver==DatabaseKind::Tdengine) {
        if (quesail::isSystemCatalogNode(target->driver,node)) return;
        const QString title=withData?"导出 TDengine 结构和数据":"导出 TDengine 结构";
        const auto path=quesail::ui::chooseExportFile(this,title,
            quesail::ui::exportContext(*target,node.database),"TDengine SQL","SQL 文件 (*.sql)",
            nullptr,QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            startBackupOperation([profile=*target,node,path,withData](const quesail::TaskContext& task) {
                return quesail::exportTdengineSql(profile,node,path,task,withData);
            },title,path,false,target->id+"/"+node.database);
        return;
    }
    if (target->driver==DatabaseKind::Ignite2 || target->driver==DatabaseKind::Ignite3) {
        if (quesail::isSystemCatalogNode(target->driver,node)) return;
        const bool ignite3=target->driver==DatabaseKind::Ignite3;
        const QString engine=ignite3?"Ignite 3":"Ignite 2";
        const QString title="导出 "+engine+" Schema 结构";
        const auto path=quesail::ui::chooseExportFile(this,title,
            quesail::ui::exportContext(*target,node.database,node.schema),engine+" Schema",
            "SQL 文件 (*.sql)",nullptr,QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            startBackupOperation([profile=*target,node,path,ignite3](const quesail::TaskContext& task) {
                return ignite3 ? quesail::exportIgnite3Schema(profile,node,path,task) :
                    quesail::exportIgnite2Schema(profile,node,path,task);
            },title,path,false,target->id+"/"+node.schema);
        return;
    }
    const bool cql = quesail::isCqlFamily(target->driver);
    if (quesail::isTrinoFamily(target->driver) || quesail::isInterSystems(target->driver) || quesail::isStreamingSql(target->driver) || target->driver == DatabaseKind::SQLServer || target->driver == DatabaseKind::TimescaleDb ||
        target->driver == DatabaseKind::CockroachDb || target->driver==DatabaseKind::YugabyteDb ||
        target->driver==DatabaseKind::PolarDbPostgres || target->driver==DatabaseKind::IvorySql || target->driver==DatabaseKind::HighGo || usesGaussWireCatalog(target->driver) ||
        usesPostgresCoordinator(target->driver) || target->driver==DatabaseKind::Doltgres || usesPostgresJdbcBindings(target->driver) ||
        target->driver == DatabaseKind::Oracle ||
        target->driver == DatabaseKind::DuckDb || target->driver == DatabaseKind::Firebird ||
        target->driver == DatabaseKind::Db2 || target->driver == DatabaseKind::Dameng || target->driver==DatabaseKind::HsqlDb || target->driver==DatabaseKind::Derby ||
        target->driver == DatabaseKind::Teradata || target->driver == DatabaseKind::Vertica || target->driver == DatabaseKind::Exasol ||
        target->driver == DatabaseKind::GBase8a || target->driver == DatabaseKind::Phoenix ||
        target->driver == DatabaseKind::ClickHouse || target->driver == DatabaseKind::Dolt ||
        target->driver == DatabaseKind::Snowflake || target->driver==DatabaseKind::DatabricksSql || target->driver==DatabaseKind::Hive || usesTranswarpWarehouse(target->driver) || quesail::usesSparkObjectDialect(target->driver) || target->driver==DatabaseKind::Impala || target->driver==DatabaseKind::BigQuery || quesail::isSpanner(target->driver) || target->driver==DatabaseKind::SapHana || cql) {
        if (target->http.enabled) return;
        if (target->driver == DatabaseKind::Db2 && target->readOnly) {
            showError("无法导出 Db2 Schema", "Db2 使用服务端临时目录结果，需要允许生成和清理结构导出记录的连接。");
            return;
        }
        const QString subject = cql ? "键空间结构" : target->driver == DatabaseKind::Oracle ?
              (withData ? "Oracle Schema 结构和数据" : "Oracle Schema 结构")
            : target->driver == DatabaseKind::DuckDb ? "DuckDB Schema 结构"
            : target->driver == DatabaseKind::Firebird ? (withData?"Firebird 数据库结构和数据":"Firebird 数据库结构")
            : quesail::isInterSystems(target->driver) ? quesail::databaseKindName(target->driver)+
                (node.kind=="database"?" 命名空间结构":" Schema 结构")
            : target->driver == DatabaseKind::Db2 ? "Db2 Schema 结构"
            : target->driver == DatabaseKind::HsqlDb ? "HyperSQL Schema 结构"
            : target->driver == DatabaseKind::Derby ? "Derby Schema 结构"
            : target->driver == DatabaseKind::Exasol ? "Exasol Schema 结构"
            : target->driver == DatabaseKind::Teradata ? "Teradata 数据库结构"
            : target->driver == DatabaseKind::GBase8a ? "GBase 8a 数据库结构"
            : target->driver == DatabaseKind::Phoenix ? "Apache Phoenix Schema 结构"
            : target->driver == DatabaseKind::Vertica ? "Vertica Schema 结构"
            : target->driver == DatabaseKind::Dameng ? "达梦 Schema 结构"
            : target->driver == DatabaseKind::ClickHouse ? "ClickHouse 数据库结构"
            : target->driver == DatabaseKind::Snowflake ? "Snowflake 结构"
            : target->driver==DatabaseKind::DatabricksSql ? "Databricks 结构"
            : quesail::isTrinoFamily(target->driver) ? quesail::databaseKindName(target->driver)+" Schema 结构"
            : target->driver==DatabaseKind::Hive ? "Hive Schema 结构"
            : target->driver==DatabaseKind::Inceptor ? "Inceptor 数据库结构"
            : quesail::usesSparkObjectDialect(target->driver) ? "Spark Schema 结构"
            : target->driver==DatabaseKind::Impala ? "Impala 数据库结构"
            : target->driver==DatabaseKind::BigQuery ? "BigQuery 数据集结构"
            : target->driver==DatabaseKind::SapHana ? "SAP HANA Schema 结构"
            : quesail::isSpanner(target->driver) ? "Spanner Schema 结构"
            : target->driver==DatabaseKind::Materialize ? "Materialize 数据库 / Schema 结构"
            : target->driver==DatabaseKind::RisingWave ? "RisingWave Schema 结构"
            : target->driver == DatabaseKind::Dolt ? (withData ? "Dolt 数据库结构和数据" : "Dolt 数据库结构")
            : target->driver == DatabaseKind::TimescaleDb ? (withData ? "TimescaleDB 结构和数据" : "TimescaleDB 结构")
            : target->driver == DatabaseKind::CockroachDb ? (withData ? "CockroachDB 结构和数据" : "CockroachDB 结构")
            : target->driver == DatabaseKind::YugabyteDb ? (withData ? "YSQL 结构和数据" : "YSQL 结构")
            : (usesPostgresJdbcBindings(target->driver) || target->driver==DatabaseKind::HighGo || usesGaussWireCatalog(target->driver) ||
               usesPostgresCoordinator(target->driver) || target->driver==DatabaseKind::Doltgres) ? databaseKindName(target->driver)+(withData ? " 结构和数据" : " 结构")
            : target->driver == DatabaseKind::IvorySql ? (withData ? "IvorySQL 结构和数据" : "IvorySQL 结构")
            : target->driver == DatabaseKind::PolarDbPostgres ? (withData ? "PolarDB 结构和数据" : "PolarDB 结构")
            : (withData ? "SQL Server 结构和数据" : "SQL Server 结构");
        const QString title = "导出 " + subject;
        const auto destination = quesail::ui::chooseExportFile(this, title,
            quesail::ui::exportContext(*target, node.database, node.kind == "schema" ? node.schema : QString{}),
            subject, cql ? "CQL 文件 (*.cql)" : "SQL 文件 (*.sql)", nullptr, QFileDialog::DontConfirmOverwrite);
        if (!destination.isEmpty())
            startBackupOperation([profile = *target, node, destination, withData](const quesail::TaskContext& task) {
                if (profile.driver==DatabaseKind::YugabyteDb || profile.driver==DatabaseKind::PolarDbPostgres ||
                    profile.driver==DatabaseKind::IvorySql || profile.driver==DatabaseKind::HighGo || usesGaussWireCatalog(profile.driver) ||
                    usesPostgresCoordinator(profile.driver) || profile.driver==DatabaseKind::Doltgres || usesPostgresJdbcBindings(profile.driver))
                    return quesail::exportPgwireSql(profile,node,destination,task,withData);
                if (profile.driver == DatabaseKind::CockroachDb)
                    return quesail::exportCockroachSchemaSql(profile,node,destination,task,withData);
                if (profile.driver == DatabaseKind::TimescaleDb)
                    return quesail::exportTimescaleSql(profile,node,destination,task,withData);
                if (profile.driver == DatabaseKind::Oracle) return quesail::exportOracleSchemaSql(profile, node, destination, task, withData);
                if (profile.driver == DatabaseKind::DuckDb) return quesail::exportDuckDbSchemaSql(profile, node, destination, task);
                if (profile.driver == DatabaseKind::Firebird) return quesail::exportFirebirdSchemaSql(profile, node, destination, task,withData);
                if (profile.driver == DatabaseKind::Dameng) return quesail::exportDamengSchemaSql(profile, node, destination, task);
                if (profile.driver == DatabaseKind::Db2) return quesail::exportDb2SchemaSql(profile, node, destination, task);
                if (profile.driver == DatabaseKind::HsqlDb) return quesail::exportHsqlSchema(profile,node,destination,task);
                if (profile.driver == DatabaseKind::Derby) return quesail::exportDerbySchema(profile,node,destination,task);
                if (profile.driver == DatabaseKind::Dolt)
                    return quesail::exportDoltDatabaseSql(profile,node,destination,withData,task);
                if (profile.driver == DatabaseKind::ClickHouse)
                    return quesail::exportClickHouseDatabaseSql(profile, node, destination, task);
                if (profile.driver==DatabaseKind::Exasol) return quesail::exportExasolStructure(profile,node,destination,task);
                if (profile.driver==DatabaseKind::Teradata) return quesail::exportTeradataStructure(profile,node,destination,task);
                if (profile.driver==DatabaseKind::GBase8a) return quesail::exportGbaseStructure(profile,node,destination,task);
                if (quesail::isInterSystems(profile.driver)) return quesail::exportInterSystemsStructure(profile,node,destination,task);
                if (quesail::isTrinoFamily(profile.driver)) return quesail::exportTrinoSchema(profile,node,destination,task);
                if (profile.driver==DatabaseKind::Phoenix) return quesail::exportPhoenixSchema(profile,node,destination,task);
                if (profile.driver==quesail::DatabaseKind::Vertica) return quesail::exportVerticaSchema(profile,node,destination,task);
                if (quesail::hasOlapWorkbench(profile.driver)) return quesail::exportOlapDatabase(profile,node,destination,task);
                if (profile.driver == DatabaseKind::Snowflake)
                    return quesail::exportSnowflakeNamespace(profile,node,destination,task);
                if (profile.driver==DatabaseKind::DatabricksSql)
                    return quesail::exportDatabricksNamespace(profile,node,destination,task);
                if (profile.driver==DatabaseKind::Hive || usesTranswarpWarehouse(profile.driver))
                    return quesail::exportHiveSchema(profile,node,destination,task);
                if (quesail::usesSparkObjectDialect(profile.driver))
                    return quesail::exportSparkSchema(profile,node,destination,task);
                if (profile.driver==DatabaseKind::SapHana)
                    return quesail::exportHanaSchema(profile,node,destination,task);
                if (quesail::isSpanner(profile.driver))
                    return quesail::exportSpannerSchema(profile,node,destination,task);
                if (profile.driver==DatabaseKind::Materialize)
                    return quesail::exportMaterializeStructure(profile,node,destination,task);
                if (profile.driver==DatabaseKind::RisingWave)
                    return quesail::exportRisingWaveSchema(profile,node,destination,task);
                if (profile.driver==DatabaseKind::BigQuery)
                    return quesail::exportBigQueryDataset(profile,node,destination,task);
                if (profile.driver==DatabaseKind::Impala)
                    return quesail::exportImpalaDatabase(profile,node,destination,task);
                if (quesail::isCqlFamily(profile.driver)) return quesail::exportCqlSchema(profile, node, destination, task);
                return quesail::exportSqlServerSchemaSql(profile, node, destination, task, withData);
            }, title, destination, false, target->id + "/" + target->database);
        return;
    }
    if (target->ssh.enabled || target->http.enabled || !target->ssl.serverName.isEmpty() ||
        !target->advanced.initialSql.isEmpty() ||
        (usesPostgresBackup(target->driver) &&
         (!target->ssl.tlsVersions.isEmpty() || !target->ssl.ciphers.isEmpty()))) {
        showError("此连接暂不能使用 SQL 转储", "SQL 转储使用数据库客户端工具，需要直接连接及可由该工具应用的连接设置。");
        return;
    }
    const QString tool = target->driver == DatabaseKind::SQLite ? "sqlite3" :
                         usesPostgresBackup(target->driver) ? "pg_dump" :
                         target->driver == DatabaseKind::MariaDB ? "mariadb-dump" : "mysqldump";
    if (backupClient(tool).isEmpty()) {
        showError("缺少数据库客户端", "请在 PATH 中提供 " + tool);
        return;
    }
    const auto destination = quesail::ui::chooseExportFile(this, "转储 SQL 文件",
        quesail::ui::exportContext(*target, node.database, node.kind == "schema" ? node.schema : QString{}),
        withData ? "结构与数据转储" : "结构转储", "SQL 文件 (*.sql)",
        nullptr, QFileDialog::DontConfirmOverwrite);
    if (!destination.isEmpty())
        startBackupOperation([target = *target, destination, withData,
                              schema = node.kind == "schema" ? node.schema : QString{}](const quesail::TaskContext& task) {
            return exportServerDatabase(target, destination, task, true, withData, schema);
        }, "转储数据库 SQL", destination, false,
        target->driver == DatabaseKind::SQLite ? QFileInfo(target->database).canonicalFilePath() :
                                                target->id + "/" + target->database);
}

void MainWindow::showQuickBackup() {
    QString id;
    const auto context = quickEntryContext(id);
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName("quickBackupDialog");
    dialog.setWindowTitle("备份与恢复");
    dialog.resize(550, 185);
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* connection = new quesail::ui::Select;
    connection->setObjectName("backupConnection");
    for (const auto& p : profiles_)
        if (p.driver == DatabaseKind::SQLite || quesail::usesStandardMySqlDialect(p.driver) || usesPostgresBackup(p.driver))
            connection->addItem(quesail::ui::connectionListIcon(p.driver),
                                p.name + " · " + quesail::databaseKindName(p.driver), p.id);
    connection->setCurrentIndex(connection->findData(id));
    auto* database = new quesail::ui::TextInput;
    database->setObjectName("backupDatabase");
    form->addRow("连接", connection);
    form->addRow("数据库", database);
    layout->addLayout(form);
    auto* description = new QLabel;
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* tools = new QHBoxLayout;
    quesail::ui::compactToolbarRow(tools, 0, 0, 0);
    tools->addStretch();
    auto* backup = new quesail::ui::PushButton("创建备份");
    auto* restore = new quesail::ui::PushButton("恢复");
    auto* close = new quesail::ui::PushButton("取消");
    auto* stop = new quesail::ui::PushButton("停止当前任务");
    backup->setObjectName("createSqliteBackup");
    restore->setObjectName("restoreSqliteBackup");
    for (auto* button : {backup, restore, stop, close}) tools->addWidget(button);
    stop->setVisible(!quickBackup_.isEmpty());
    layout->addLayout(tools);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(stop, &QPushButton::clicked, &dialog, [this, &dialog] {
        if (!quickBackup_.isEmpty()) tasks_->cancel(quickBackup_);
        dialog.reject();
    });
    const auto update = [&] {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) {
            return p.id == connection->currentData().toString();
        });
        const auto kind = profile != profiles_.cend() ? profile->driver : DatabaseKind::Unknown;
        database->setEnabled(usesPostgresBackup(kind) || quesail::usesStandardMySqlDialect(kind));
        database->setText(profile == profiles_.cend() || kind == DatabaseKind::SQLite ? QString{} :
                          profile->id == id && !context.database.isEmpty() ? context.database : profile->database);
        backup->setEnabled(kind != DatabaseKind::Unknown && quickBackup_.isEmpty());
        restore->setEnabled((kind == DatabaseKind::SQLite || usesPostgresBackup(kind)) && quickBackup_.isEmpty());
        description->setText(usesPostgresBackup(kind) ? "用 pg_dump 创建数据库归档。恢复需要一个空数据库。"
            : quesail::usesStandardMySqlDialect(kind) ? "用 mysqldump 导出结构、数据、例程和事件。事务表使用一致性快照。"
            : kind == DatabaseKind::SQLite ? "创建 SQLite 快照，或将备份恢复为新的数据库文件。"
            : "请选择 SQLite、MySQL 或 PostgreSQL 连接。");
    };
    connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, update);
    update();
    connect(backup, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    connect(restore, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(3); });
    const auto action = dialog.exec();
    if (action != 2 && action != 3) return;
    auto selected = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto& p) {
        return p.id == connection->currentData().toString();
    });
    if (selected == profiles_.end()) return;
    if (selected->driver != DatabaseKind::SQLite) {
        auto profile = *selected;
        profile.database = database->text().trimmed();
        if (profile.database.isEmpty() || profile.database.contains(QChar::Null)) {
            showError("请选择数据库", "填写要备份或恢复的数据库名称。"); return;
        }
        if (profile.ssh.enabled || profile.http.enabled || !profile.ssl.serverName.isEmpty() || !profile.advanced.initialSql.isEmpty() ||
            (usesPostgresBackup(profile.driver) && (!profile.ssl.tlsVersions.isEmpty() || !profile.ssl.ciphers.isEmpty()))) {
            showError("连接不支持此备份工具", "请使用直接连接，并保留数据库需要的证书验证设置。"); return;
        }
        const bool pg = usesPostgresBackup(profile.driver);
        const bool restoring = action == 3;
        if (restoring && (!pg || profile.readOnly)) {
            showError("无法恢复", "请选择可写的 PostgreSQL 连接。"); return;
        }
        const QString tool = restoring ? "pg_restore" : pg ? "pg_dump" : "mysqldump";
        if (backupClient(tool).isEmpty()) { showError("缺少数据库客户端", "请安装并在 PATH 中提供 " + tool); return; }
        const auto file = restoring
            ? QFileDialog::getOpenFileName(this, "打开 PostgreSQL 归档", {}, "PostgreSQL 归档 (*.dump *.backup);;所有文件 (*)")
            : quesail::ui::chooseExportFile(this, "保存数据库备份", quesail::ui::exportContext(profile),
                "数据库备份", pg ? "PostgreSQL 归档 (*.dump)" : "SQL 文件 (*.sql)",
                nullptr, QFileDialog::DontConfirmOverwrite);
        if (file.isEmpty()) return;
        if (restoring && quesail::ui::MessageDialog::question(this, "恢复 PostgreSQL 数据库",
                QString("将恢复到 %1 / %2。目标库须为空，且请确认归档来自可信来源。").arg(profile.name, profile.database),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        if (!promptPassword(*selected)) return;
        profile.password = selected->password;
        startBackupOperation([profile, file, restoring](const quesail::TaskContext& task) {
            return restoring ? restorePostgres(profile, file, task) : exportServerDatabase(profile, file, task);
        }, restoring ? QString("恢复 PostgreSQL 数据库") : QString("备份数据库"),
           restoring ? profile.database : file, false, profile.id + "/" + profile.database, !restoring);
        return;
    }
    const auto source = action == 2 ? selected->database :
        QFileDialog::getOpenFileName(this, "选择 SQLite 备份", {}, "SQLite 文件 (*.sqlite *.sqlite3 *.db);;所有文件 (*)");
    if (source.isEmpty()) return;
    const auto destination = quesail::ui::chooseExportFile(this,
        action == 2 ? "保存 SQLite 备份" : "恢复为新的 SQLite 数据库",
        quesail::ui::exportContext(*selected), action == 2 ? "数据库备份" : "数据库恢复",
        "SQLite 文件 (*.sqlite *.sqlite3 *.db)", nullptr, QFileDialog::DontConfirmOverwrite);
    if (!destination.isEmpty()) startSqliteBackup(source, destination);
}

void MainWindow::startSqliteBackup(const QString& source, const QString& destination, bool scheduled) {
    startBackupOperation([source, destination](const quesail::TaskContext& task) {
        return copySqliteDatabase(source, destination, task);
    }, scheduled ? QString("定时备份 SQLite") : QString("复制 SQLite 数据库"),
       destination, scheduled, QFileInfo(source).canonicalFilePath());
}

void MainWindow::startBackupOperation(std::function<QString(const quesail::TaskContext&)> operation,
                                      const QString& title, const QString& destination, bool scheduled,
                                      const QString& resource, bool fileOutput) {
    if (!quickBackup_.isEmpty()) {
        if (!scheduled) status_->setText("已有一项备份或恢复正在运行");
        return;
    }
    const auto output = fileOutput ? QFileInfo(destination).absoluteFilePath() : QString{};
    QString rejection;
    quickBackup_ = tasks_->submit({title, destination, resource, output},
        [operation = std::move(operation), output](const quesail::TaskContext& task) {
            const quesail::OperationTimer timing(quesail::TimedOperation::BackupOrRestore);
            task.report({0, 0, quesail::TaskUnit::Items, "正在准备数据库任务"});
            quesail::TaskResult result;
            result.error = operation(task);
            result.cancelled = !result.error.isEmpty() && task.cancel->load();
            if (result.error.isEmpty()) {
                result.detail = "操作已完成";
                if (!output.isEmpty()) result.artifacts << output;
            }
            return result;
        }, &rejection);
    if (quickBackup_.isEmpty()) {
        status_->setText(rejection);
        return;
    }
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(tasks_, &quesail::BackgroundTasks::finished, this,
            [this, connection, destination, scheduled](const QString& id, const quesail::TaskResult& result) {
        if (id != quickBackup_) return;
        QObject::disconnect(*connection);
        quickBackup_.clear();
        const auto error = result.cancelled && result.error.isEmpty() ? QString("任务已取消") : result.error;
        if (scheduled) {
            auto state = quickBackupSchedule_;
            state["lastFinished"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            state["lastResult"] = error.isEmpty() ? QFileInfo(destination).fileName() : error;
            if (!saveQuickBackupSchedule(state)) quickBackupTimer_->stop();
        }
        status_->setText(error.isEmpty() ? "操作完成，可在任务列表查看结果。" :
                         result.cancelled ? "备份或恢复已取消" : "备份或恢复失败，可在任务列表查看详情。");
    });
    status_->setText("已提交到后台任务列表。");
}

bool MainWindow::saveQuickBackupSchedule(const QJsonObject& state) {
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        store.putDocument(scheduleKey, QJsonDocument(state).toJson(QJsonDocument::Compact));
        quickBackupSchedule_ = state;
        if (state["enabled"].toBool()) quickBackupTimer_->start();
        else quickBackupTimer_->stop();
        return true;
    } catch (const std::exception& e) {
        showError("无法保存自动运行设置", QString::fromUtf8(e.what()));
        return false;
    }
}

void MainWindow::loadQuickAutomation() {
    quickBackupTimer_ = new QTimer(this);
    quickBackupTimer_->setInterval(30000);
    connect(quickBackupTimer_, &QTimer::timeout, this, [this] { runScheduledBackup(); });
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        if (const auto state = store.document(scheduleKey)) {
            quickBackupSchedule_ = QJsonDocument::fromJson(*state).object();
            if (autoConnectOnStartup_ && quickBackupSchedule_["enabled"].toBool())
                quickBackupTimer_->start();
        }
    } catch (const std::exception& e) {
        status_->setText(QString("无法读取自动备份设置  %1").arg(QString::fromUtf8(e.what())));
    }
}

void MainWindow::runScheduledBackup(bool now) {
    if (!quickBackup_.isEmpty()) {
        if (now) status_->setText("已有一项备份或恢复正在运行");
        return;
    }
    const auto& state = quickBackupSchedule_;
    if (state.isEmpty() || (!now && !state["enabled"].toBool())) return;
    const auto last = QDateTime::fromString(state["lastFinished"].toString(), Qt::ISODate);
    const auto interval = std::clamp(state["interval"].toInt(60), 1, 1440);
    const auto current = QDateTime::currentDateTimeUtc();
    if (!now && last.isValid() && current < last.addSecs(interval * 60)) return;
    const auto id = state["connection"].toString();
    const auto source = state["source"].toString();
    const auto directory = state["directory"].toString();
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
    if (profile == profiles_.cend() || profile->driver != DatabaseKind::SQLite ||
        profile->database != source || !QFileInfo(directory).isDir()) {
        auto disabled = state;
        disabled["enabled"] = false;
        disabled["lastResult"] = "连接或备份目录已变化。请重新选择目标。";
        if (!saveQuickBackupSchedule(disabled)) quickBackupTimer_->stop();
        status_->setText(disabled["lastResult"].toString());
        return;
    }
    const auto scope = quesail::ui::exportContext(*profile);
    const auto timestamp = current.toLocalTime();
    const QDir output(directory);
    auto name = quesail::ui::exportStem(scope, "自动备份", timestamp) + ".sqlite";
    for (int copy = 2; output.exists(name); ++copy)
        name = quesail::ui::exportStem(scope, QString("自动备份-%1").arg(copy), timestamp) + ".sqlite";
    const auto file = output.filePath(name);
    startSqliteBackup(source, file, true);
}

void MainWindow::showQuickAutomation() {
    if (!quickBackup_.isEmpty()) { status_->setText("请等当前备份或恢复结束后再编辑自动运行设置"); return; }
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName("quickAutomationDialog");
    dialog.setWindowTitle("自动运行");
    dialog.resize(570, 280);
    auto* layout = new QVBoxLayout(&dialog);
    auto* headline = new QLabel("SQLite 定时备份");
    headline->setObjectName("sectionTitle");
    layout->addWidget(headline);
    auto* form = new QFormLayout;
    auto* connection = new quesail::ui::Select;
    connection->setObjectName("automationConnection");
    for (const auto& p : profiles_)
        if (p.driver == DatabaseKind::SQLite) {
            connection->addItem(quesail::ui::connectionListIcon(p.driver), p.name, p.id);
            connection->setItemData(connection->count() - 1, p.database, Qt::UserRole + 1);
        }
    if (const auto index = connection->findData(quickBackupSchedule_["connection"].toString()); index >= 0)
        connection->setCurrentIndex(index);
    form->addRow("SQLite 连接", connection);
    auto* folderRow = new QHBoxLayout;
    auto* folder = new quesail::ui::TextInput;
    folder->setObjectName("automationBackupFolder");
    folder->setText(quickBackupSchedule_["directory"].toString(quesail::ui::exportDirectory(this)));
    auto* choose = new quesail::ui::PushButton("选择");
    folderRow->addWidget(folder, 1); folderRow->addWidget(choose);
    form->addRow("备份目录", folderRow);
    auto* interval = new quesail::ui::NumberInput;
    interval->setRange(1, 1440);
    interval->setValue(quickBackupSchedule_["interval"].toInt(60));
    interval->setSuffix(" 分钟");
    form->addRow("执行间隔", interval);
    auto* enabled = new quesail::ui::CheckBox("在 Quesail 运行时自动备份");
    enabled->setChecked(quickBackupSchedule_["enabled"].toBool());
    form->addRow({}, enabled);
    layout->addLayout(form);
    auto* last = new QLabel(quickBackupSchedule_["lastResult"].toString("还没有运行记录"));
    last->setTextFormat(Qt::PlainText);
    last->setWordWrap(true);
    last->setObjectName("muted");
    layout->addWidget(last);
    auto* buttons = new quesail::ui::FormButtons;
    buttons->setStandardButtons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* run = buttons->addButton("保存并运行一次", QDialogButtonBox::ActionRole);
    run->setEnabled(quickBackup_.isEmpty());
    layout->addWidget(buttons);
    connect(choose, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, "选择备份目录", folder->text());
        if (!path.isEmpty()) folder->setText(path);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto save = [&](bool now) {
        const auto output = QFileInfo(folder->text()).canonicalFilePath();
        if (connection->currentIndex() < 0 || output.isEmpty() || !QFileInfo(output).isDir()) {
            quesail::ui::MessageDialog::warning(&dialog, "备份配置未保存", "请选择 SQLite 连接和现有的备份目录。"); return;
        }
        auto state = quickBackupSchedule_;
        state["connection"] = connection->currentData().toString();
        state["source"] = connection->currentData(Qt::UserRole + 1).toString();
        state["directory"] = output;
        state["interval"] = interval->value();
        state["enabled"] = enabled->isChecked();
        if (state["enabled"].toBool() && state["lastFinished"].toString().isEmpty())
            state["lastFinished"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        if (saveQuickBackupSchedule(state)) {
            dialog.accept();
            if (now) runScheduledBackup(true);
        }
    };
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] { save(false); });
    connect(run, &QPushButton::clicked, &dialog, [&] { save(true); });
    dialog.exec();
}
