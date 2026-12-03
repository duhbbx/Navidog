#include "navidog/scheduled_jobs.hpp"
#include "navidog/catalog.hpp"
#include "scheduled_jobs_vendor.hpp"

#include <QDateTime>
#include <QRegularExpression>
#include <stdexcept>
#include <tuple>

namespace navidog {
namespace {
using Kind = DatabaseKind;
using Action = ScheduledJobAction;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString quoted(QString text, Kind kind) {
    text.replace('\'', "''");
    if (supportsPgCron(kind))
        text.replace('\\', "\\\\");
    return (kind == Kind::SQLServer ? QString("N'") : supportsPgCron(kind) ? QString("E'") : QString("'"))
        + text + '\'';
}

QString valueOrNull(const QString &text, Kind kind) {
    return text.isEmpty() ? QString("NULL") : quoted(text, kind);
}

QString boolSql(bool value) { return value ? "TRUE" : "FALSE"; }
QString bitSql(bool value) { return value ? "1" : "0"; }

QString oracleJob(const ScheduledJob &job) {
    const auto name = quoteIdentifier(job.name, Kind::Oracle);
    return quoted(job.owner.isEmpty() ? name : quoteIdentifier(job.owner, Kind::Oracle) + '.' + name, Kind::Oracle);
}

QString oracleBlock(const QStringList &lines) {
    return "BEGIN\n  " + lines.join("\n  ") + "\nEND;";
}

QString blockTag(const QString &source) {
    QString tag = "$navidog$";
    while (source.contains(tag))
        tag.insert(tag.size() - 1, '_');
    return tag;
}

qlonglong pgJobId(const QString &key) {
    bool ok = false;
    const qlonglong id = key.toLongLong(&ok);
    if (!ok || id <= 0)
        fail("无法识别 pg_cron 任务编号。");
    return id;
}

QString agentId(const QString &key) {
    static const QRegularExpression guid("^[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}$");
    if (!guid.match(key).hasMatch())
        fail("无法识别 SQL Server Agent 作业编号。");
    return "'" + key + "'";
}

QString dateTime(const QString &text, bool timeZone) {
    const auto value = text.trimmed();
    if (value.isEmpty())
        return {};
    static const QRegularExpression offset("^[+-](?:0[0-9]|1[0-4]):[0-5][0-9]$");
    const auto date = QDate::fromString(value.left(10), Qt::ISODate);
    const auto time = QTime::fromString(value.mid(11, 8), "HH:mm:ss");
    if (!date.isValid() || !time.isValid() || value.size() != (timeZone ? 26 : 19) || value.at(10) != ' ' ||
        (timeZone && (value.at(19) != ' ' || !offset.match(value.mid(20)).hasMatch()))) {
        fail(timeZone ? "请输入 YYYY-MM-DD HH:mm:ss +HH:mm 格式的时间。" : "请输入 YYYY-MM-DD HH:mm:ss 格式的时间。");
    }
    return value;
}

QString oracleTime(const QString &value) {
    if (value.isEmpty())
        return "NULL";
    return "TO_TIMESTAMP_TZ(" + quoted(dateTime(value, true), Kind::Oracle) +
        ", 'YYYY-MM-DD HH24:MI:SS TZH:TZM')";
}

QString agentDate(const QString &value, int start) {
    auto digits = value.mid(start, start ? 8 : 10);
    digits.remove('-').remove(':');
    return digits;
}

bool flag(const QVariant &value) {
    const auto text = value.toString().trimmed().toLower();
    return text == "t" || text == "true" || text == "1";
}

auto changesCompared(const ScheduledJob &job) {
    return std::tie(job.name, job.owner, job.database, job.body, job.schedule, job.startAt, job.endAt, job.comment,
                    job.enabled, job.preserve, job.once, job.intervalDays, job.stepId, job.scheduleId, job.editable,
                    job.program, job.programSchema, job.revision, job.stepName, job.scheduleName, job.maxInvocations);
}

void requireJobFields(Kind kind, const ScheduledJob &job, bool creating) {
    if (creating || kind == Kind::SQLServer) {
        const int limit = kind == Kind::SQLServer ? 128 : kind == Kind::Oracle ? 128 : 63;
        if (job.name.trimmed().isEmpty() || job.name.size() > limit)
            fail(QString("请输入任务名称，最多 %1 个字符。").arg(limit));
    }
    const int maxBody = kind == Kind::Oracle ? 4000 : 256 * 1024;
    if (job.body.trimmed().isEmpty() || job.body.toUtf8().size() > maxBody)
        fail(QString("请输入任务内容，最多 %1 字节。").arg(maxBody));
    for (const auto &text : {job.name, job.database, job.body, job.schedule, job.startAt, job.endAt, job.comment})
        if (text.contains(QChar::Null))
            fail("任务字段包含无效字符。");
    if (supportsPgCron(kind) && (job.schedule.trimmed().isEmpty() || job.schedule.size() > 512))
        fail("请输入 pg_cron 表达式，例如 0 2 * * *。");
    if (kind != Kind::Oracle && job.database.trimmed().isEmpty())
        fail("请输入任务的执行数据库。");
    if (!supportsPgCron(kind) && job.comment.size() > (kind == Kind::Oracle ? 240 : 512))
        fail("任务注释超出长度上限。");
}

QString pgSave(Kind kind, const ScheduledJob &old, const ScheduledJob &job) {
    if (!old.key.isEmpty()) {
        QStringList args;
        if (job.schedule != old.schedule)
            args << "schedule := " + quoted(job.schedule, kind);
        if (job.body != old.body)
            args << "command := " + quoted(job.body, kind);
        if (job.database != old.database)
            args << "database := " + quoted(job.database, kind);
        if (job.enabled != old.enabled)
            args << "active := " + boolSql(job.enabled);
        return args.isEmpty() ? QString{} : QString("SELECT cron.alter_job(%1,\n  %2);")
            .arg(pgJobId(old.key)).arg(args.join(",\n  "));
    }

    // pg_cron's named functions upsert. Check the owner and name first,
    // then use the allocated ID to detect a concurrent external upsert when
    // the role can read the sequence.
    const auto name = quoted(job.name, kind);
    const auto lock = kind == Kind::YugabyteDb ? QString{} :
        "  PERFORM pg_catalog.pg_advisory_xact_lock(pg_catalog.hashtext(current_user), pg_catalog.hashtext("
        + name + "));\n";
    const auto sql = "DECLARE\n  new_job_id bigint;\nBEGIN\n" + lock +
        "  IF EXISTS (SELECT 1 FROM cron.job WHERE jobname = " + name +
        " AND username = current_user) THEN\n    RAISE EXCEPTION 'A job with this name already exists';\n  END IF;\n"
        "  new_job_id := cron.schedule_in_database(" + name + ",\n    " + quoted(job.schedule, kind) + ",\n    " +
        quoted(job.body, kind) + ",\n    " + quoted(job.database, kind) + ", NULL, " + boolSql(job.enabled) +
        ");\n  IF pg_catalog.has_sequence_privilege('cron.jobid_seq', 'SELECT,USAGE') THEN\n"
        "    IF new_job_id <> pg_catalog.currval('cron.jobid_seq') THEN\n"
        "      RAISE EXCEPTION 'A job with this name already exists';\n    END IF;\n  END IF;\nEND;";
    const auto tag = blockTag(sql);
    return "DO " + tag + "\n" + sql + '\n' + tag + ';';
}

QString oracleSave(const ScheduledJob &old, const ScheduledJob &draft) {
    auto job = draft;
    const auto schedule = job.schedule.trimmed();
    if (job.startAt.isEmpty() && schedule.isEmpty())
        fail("单次执行的任务需要开始时间。");
    if (schedule.size() > 2000)
        fail("Oracle 重复规则最多可输入 2000 个字符。");
    const auto starts = oracleTime(job.startAt);
    const auto ends = oracleTime(job.endAt);
    if (old.key.isEmpty()) {
        // New names use a normal Oracle identifier in the connected schema.
        static const QRegularExpression identifier("^[A-Za-z][A-Za-z0-9_$#]{0,29}$");
        if (!identifier.match(job.name).hasMatch())
            fail("新任务名称须以英文字母开头，仅可包含字母、数字、_、$、#，最多 30 个字符。");
        job.name = job.name.toUpper();
        return oracleBlock({"DBMS_SCHEDULER.CREATE_JOB(\n    job_name => " + oracleJob(job)
            + ",\n    job_type => 'PLSQL_BLOCK',\n    job_action => " + quoted(job.body, Kind::Oracle)
            + ",\n    start_date => " + starts + ",\n    repeat_interval => " + valueOrNull(schedule, Kind::Oracle)
            + ",\n    end_date => " + ends + ",\n    auto_drop => " + boolSql(!job.preserve)
            + ",\n    enabled => " + boolSql(job.enabled)
            + ",\n    comments => " + valueOrNull(job.comment, Kind::Oracle) + ");"});
    }

    QStringList attributes;
    const auto name = oracleJob(old);
    if (job.enabled != old.enabled)
        fail("请从任务列表启用或停用现有 Oracle 任务。");
    const auto add = [&](const QString &attribute, const QString &value) {
        const auto prefix = "SYS.JOBATTR(" + name + ", '" + attribute + "'";
        attributes << (value == "NULL" ? prefix + ')' : prefix + ", " + value + ')');
    };
    if (job.body != old.body) add("job_action", quoted(job.body, Kind::Oracle));
    if (schedule != old.schedule) add("repeat_interval", valueOrNull(schedule, Kind::Oracle));
    if (job.startAt != old.startAt) add("start_date", starts);
    if (job.endAt != old.endAt) add("end_date", ends);
    if (job.comment != old.comment) add("comments", valueOrNull(job.comment, Kind::Oracle));
    if (job.preserve != old.preserve) add("auto_drop", boolSql(!job.preserve));
    if (attributes.isEmpty())
        return {};
    return oracleBlock({"DBMS_SCHEDULER.SET_JOB_ATTRIBUTES(\n    SYS.JOBATTR_ARRAY(\n      "
        + attributes.join(",\n      ") + "\n    ), 'TRANSACTIONAL');"});
}

QString agentBatch(const QStringList &calls) {
    if (calls.isEmpty())
        return {};
    return "SET NOCOUNT ON;\nSET XACT_ABORT ON;\nBEGIN TRY\n  BEGIN TRANSACTION;\n"
        "  DECLARE @job_id uniqueidentifier, @result int;\n  " +
        calls.join(";\n  IF @result <> 0 RAISERROR ('SQL Server Agent rejected the change.', 16, 1);\n  ") +
        ";\n  IF @result <> 0 RAISERROR ('SQL Server Agent rejected the change.', 16, 1);\n"
        "  COMMIT TRANSACTION;\nEND TRY\nBEGIN CATCH\n  IF XACT_STATE() <> 0 ROLLBACK TRANSACTION;\n"
        "  DECLARE @message nvarchar(2048) = ERROR_MESSAGE();\n  RAISERROR (N'%s', 16, 1, @message);\nEND CATCH;";
}

QString agentSave(const ScheduledJob &old, const ScheduledJob &job) {
    constexpr auto kind = Kind::SQLServer;
    const auto start = dateTime(job.startAt, false);
    if (start.isEmpty() || start.left(10) < "1990-01-01")
        fail("请输入 1990-01-01 或之后的开始时间。");
    if (job.intervalDays < 1 || job.intervalDays > 365)
        fail("重复间隔须为 1 到 365 天。");
    const auto freq = job.once ? QString("1") : QString("4");
    const auto days = QString::number(job.once ? 1 : job.intervalDays);
    const auto startArgs = ", @active_start_date = " + agentDate(start, 0) + ", @active_start_time = " + agentDate(start, 11);
    if (old.key.isEmpty()) {
        return agentBatch({
            "EXEC @result = msdb.dbo.sp_add_job @job_name = " + quoted(job.name, kind) + ",\n    @enabled = "
                + bitSql(job.enabled) + ", @description = " + quoted(job.comment, kind) + ", @job_id = @job_id OUTPUT",
            "EXEC @result = msdb.dbo.sp_add_jobstep @job_id = @job_id, @step_name = N'SQL', @subsystem = N'TSQL',\n"
                "    @database_name = " + quoted(job.database, kind) + ", @command = " + quoted(job.body, kind),
            "DECLARE @schedule_name sysname = N'Navidog-' + CONVERT(nvarchar(36), @job_id)",
            "EXEC @result = msdb.dbo.sp_add_jobschedule @job_id = @job_id, @name = @schedule_name,\n"
                "    @freq_type = " + freq + ", @freq_interval = " + days + ", @freq_subday_type = 1" + startArgs,
            "EXEC @result = msdb.dbo.sp_add_jobserver @job_id = @job_id"
        });
    }
    const auto id = agentId(old.key);
    QStringList calls, fields;
    if (job.name != old.name) fields << "@new_name = " + quoted(job.name, kind);
    if (job.comment != old.comment) fields << "@description = " + quoted(job.comment, kind);
    if (job.enabled != old.enabled) fields << "@enabled = " + bitSql(job.enabled);
    if (!fields.isEmpty())
        calls << "EXEC @result = msdb.dbo.sp_update_job @job_id = " + id + ",\n    " + fields.join(", ");
    fields.clear();
    if (job.body != old.body) fields << "@command = " + quoted(job.body, kind);
    if (job.database != old.database) fields << "@database_name = " + quoted(job.database, kind);
    if (!fields.isEmpty())
        calls << "EXEC @result = msdb.dbo.sp_update_jobstep @job_id = " + id + ", @step_id = " +
            QString::number(old.stepId) + ",\n    " + fields.join(", ");
    if (job.once != old.once || (!job.once && job.intervalDays != old.intervalDays) || job.startAt != old.startAt) {
        const auto scheduleId = QString::number(old.scheduleId);
        calls << "IF (SELECT COUNT(*) FROM msdb.dbo.sysjobschedules WITH (UPDLOCK, HOLDLOCK) WHERE schedule_id = "
            + scheduleId + ") <> 1\n    RAISERROR ('This schedule is now shared or missing.', 16, 1)";
        calls << "EXEC @result = msdb.dbo.sp_update_schedule @schedule_id = " + scheduleId
            + ",\n    @freq_type = " + freq + ", @freq_interval = " + days + ", @freq_subday_type = 1" + startArgs;
    }
    return agentBatch(calls);
}

QString controlSql(Kind kind, Action action, const ScheduledJob &job) {
    if (job.key.isEmpty())
        fail("请先选择一个任务。");
    const bool remove = action == Action::Remove;
    const bool enable = action == Action::Enable;
    if (supportsPgCron(kind)) {
        const auto id = QString::number(pgJobId(job.key));
        return remove ? "SELECT cron.unschedule(" + id + ");"
            : "SELECT cron.alter_job(" + id + ", active := " + boolSql(enable) + ");";
    }
    if (kind == Kind::Oracle)
        return oracleBlock({(remove ? QString("DBMS_SCHEDULER.DROP_JOB(") :
            enable ? QString("DBMS_SCHEDULER.ENABLE(") : QString("DBMS_SCHEDULER.DISABLE(")) + oracleJob(job) + ");"});
    const auto id = agentId(job.key);
    return agentBatch({remove ? "EXEC @result = msdb.dbo.sp_delete_job @job_id = " + id + ", @delete_unused_schedule = 1"
        : "EXEC @result = msdb.dbo.sp_update_job @job_id = " + id + ", @enabled = " + bitSql(enable)});
}

QueryResult execute(Database &db, const QString &sql, const Cancellation &cancel, int maxRows = 2) {
    if (cancel->load())
        fail("操作已停止。");
    QueryLimits limits;
    limits.maxRows = maxRows;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 256 * 1024;
    limits.rejectInvalidTextEncoding = true;
    auto result = db.executeDefinition(sql, limits, cancel);
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.cancelled)
        fail("操作已停止。");
    return result;
}

QString identityCondition(Kind kind, const ScheduledJob &job) {
    if (supportsPgCron(kind))
        return "jobid = " + QString::number(pgJobId(job.key));
    if (kind == Kind::Oracle)
        return "owner = " + quoted(job.owner, kind) + " AND job_name = " + quoted(job.name, kind);
    return "j.job_id = " + agentId(job.key);
}

QString agentStamp(const QVariant &dateValue, const QVariant &timeValue) {
    const auto date = QDate::fromString(dateValue.toString(), "yyyyMMdd");
    const auto time = QTime::fromString(timeValue.toString().rightJustified(6, '0'), "HHmmss");
    return date.isValid() && time.isValid() ? date.toString(Qt::ISODate) + ' ' + time.toString("HH:mm:ss") : QString{};
}

ScheduledJobResult readJobs(Database &db, Kind kind, const ScheduledJob &selected, const Cancellation &cancel) {
    ScheduledJobResult outcome;
    const bool details = !selected.key.isEmpty();
    const auto where = details ? " WHERE " + identityCondition(kind, selected) : QString{};
    QString sql;
    if (supportsPgCron(kind)) {
        // pg_cron must be installed in this database. The API used to create
        // initially disabled jobs is available starting in pg_cron 1.4.
        const auto capability = execute(db,
            "SELECT pg_catalog.to_regprocedure('cron.schedule_in_database(text,text,text,text,text,boolean)') "
            "IS NOT NULL AND pg_catalog.to_regprocedure('cron.alter_job(bigint,text,text,text,text,boolean)') IS NOT NULL",
            cancel);
        if (!flag(capability.rows.value(0).value(0)))
            fail("当前数据库未安装支持任务管理的 pg_cron（需 1.4 或以上）。请选择安装该扩展的数据库。");
        sql = "SELECT jobid::text, COALESCE(jobname, ''), username, database, active, schedule" +
            (details ? QString(", command") : QString{}) + " FROM cron.job" + where + " ORDER BY jobid";
    } else if (kind == Kind::Oracle) {
        sql = "SELECT owner, job_name, enabled, state, COALESCE(repeat_interval, schedule_name), "
              "TO_CHAR(next_run_date, 'YYYY-MM-DD HH24:MI:SS TZH:TZM')" +
            (details ? QString(", job_type, job_action, comments, auto_drop, program_name, schedule_type, "
                              "TO_CHAR(start_date, 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), "
                              "TO_CHAR(end_date, 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), schedule_name, destination") : QString{}) +
            " FROM all_scheduler_jobs" + where +
            " ORDER BY CASE WHEN owner = SYS_CONTEXT('USERENV','CURRENT_SCHEMA') THEN 0 ELSE 1 END, owner, job_name";
    } else {
        const auto edition = execute(db, "SELECT CONVERT(int, SERVERPROPERTY('EngineEdition'))", cancel)
            .rows.value(0).value(0).toInt();
        if (edition == 4 || edition == 5 || edition == 6 || edition == 11 || edition == 12)
            fail("此 SQL Server 版本不提供 SQL Server Agent。");
        sql = "SELECT CONVERT(varchar(36), j.job_id), j.name, SUSER_SNAME(j.owner_sid), j.enabled" +
            (details ? QString(", j.description, step.step_id, step.subsystem, step.database_name, step.command, "
                "(SELECT COUNT(*) FROM msdb.dbo.sysjobsteps s WHERE s.job_id = j.job_id), "
                "(SELECT COUNT(*) FROM msdb.dbo.sysjobschedules a WHERE a.job_id = j.job_id), "
                "s.schedule_id, s.freq_type, s.freq_interval, s.freq_subday_type, s.active_start_date, s.active_start_time, "
                "(SELECT COUNT(*) FROM msdb.dbo.sysjobschedules b WHERE b.schedule_id = s.schedule_id)") : QString{}) +
            " FROM msdb.dbo.sysjobs_view j" +
            (details ? QString(" OUTER APPLY (SELECT TOP (1) step_id, subsystem, database_name, command "
                "FROM msdb.dbo.sysjobsteps t WHERE t.job_id = j.job_id ORDER BY step_id) step "
                "OUTER APPLY (SELECT TOP (1) s.schedule_id, s.freq_type, s.freq_interval, s.freq_subday_type, "
                "s.active_start_date, s.active_start_time FROM msdb.dbo.sysjobschedules a "
                "JOIN msdb.dbo.sysschedules s ON s.schedule_id = a.schedule_id WHERE a.job_id = j.job_id "
                "ORDER BY s.schedule_id) s") : QString{}) + where + " ORDER BY j.name";
    }
    const auto result = execute(db, sql, cancel, details ? 2 : 500);
    if (details && (result.rows.size() != 1 || result.cellTruncated || result.truncated))
        fail("任务已不存在、当前账号无权查看，或任务定义超出可编辑大小。");
    outcome.truncated = result.truncated || result.cellTruncated;
    for (const auto &row : result.rows) {
        ScheduledJob job;
        if (supportsPgCron(kind)) {
            job.key = row.value(0).toString();
            job.name = row.value(1).toString();
            job.owner = row.value(2).toString();
            job.database = row.value(3).toString();
            job.enabled = flag(row.value(4));
            job.schedule = row.value(5).toString();
            job.body = row.value(6).toString();
        } else if (kind == Kind::Oracle) {
            job.owner = row.value(0).toString();
            job.name = row.value(1).toString();
            job.key = job.name;
            job.enabled = flag(row.value(2));
            job.state = row.value(3).toString();
            job.schedule = row.value(4).toString();
            job.nextRun = row.value(5).toString();
            job.body = row.value(7).toString();
            job.comment = row.value(8).toString();
            job.preserve = !flag(row.value(9));
            job.startAt = row.value(12).toString();
            job.endAt = row.value(13).toString();
            const auto scheduleType = row.value(11).toString();
            job.editable = row.value(6).toString() == "PLSQL_BLOCK" && row.value(10).isNull() &&
                row.value(14).isNull() && row.value(15).isNull() &&
                (scheduleType == "ONCE" || scheduleType == "CALENDAR");
        } else {
            job.key = row.value(0).toString();
            job.name = row.value(1).toString();
            job.owner = row.value(2).toString();
            job.enabled = flag(row.value(3));
            job.comment = row.value(4).toString();
            job.stepId = row.value(5).toInt();
            job.database = row.value(7).toString();
            job.body = row.value(8).toString();
            job.scheduleId = row.value(11).toInt();
            const auto freq = row.value(12).toInt();
            job.once = freq == 1;
            job.intervalDays = job.once ? 1 : row.value(13).toInt();
            job.startAt = agentStamp(row.value(15), row.value(16));
            job.editable = row.value(6).toString() == "TSQL" && row.value(9).toInt() == 1 &&
                row.value(10).toInt() == 1 && row.value(17).toInt() == 1 && (job.once || freq == 4) &&
                row.value(14).toInt() == 1 && !job.startAt.isEmpty();
        }
        outcome.jobs << job;
    }
    return outcome;
}

} // namespace

bool supportsPgCron(DatabaseKind kind) {
    return kind == Kind::PostgreSQL || kind == Kind::PolarDbPostgres || kind == Kind::YugabyteDb;
}

bool supportsScheduledJobs(DatabaseKind kind) {
    return supportsPgCron(kind) || kind == Kind::Oracle || kind == Kind::SQLServer || scheduler::hasVendorAdapter(kind);
}

bool supportsScheduledJobToggle(DatabaseKind kind) {
    return supportsScheduledJobs(kind) && kind != Kind::Db2;
}

bool usesOracleScheduler(DatabaseKind kind) {
    return kind == Kind::Oracle || kind == Kind::OceanBaseOracle;
}

QString scheduledJobsName(DatabaseKind kind) {
    if (supportsPgCron(kind)) return "pg_cron";
    if (kind == Kind::Oracle) return "Oracle Scheduler";
    if (kind == Kind::SQLServer) return "SQL Server Agent";
    if (kind == Kind::Dameng) return "达梦作业";
    if (kind == Kind::Kingbase) return "KingbaseES Scheduler";
    if (kind == Kind::Db2) return "Db2 Administrative Task Scheduler";
    if (kind == Kind::OceanBaseOracle) return "OceanBase Scheduler";
    return {};
}

QString scheduledJobSql(DatabaseKind kind, const ScheduledJobRequest &request) {
    if (!supportsScheduledJobs(kind))
        fail("当前数据库没有受支持的调度任务入口。");
    if (request.action == Action::Read || request.action == Action::List)
        return {};
    if (!request.selected.key.isEmpty() && request.action == Action::Save && !request.selected.editable)
        fail("该任务使用当前表单无法编辑的定义。");
    if (scheduler::hasVendorAdapter(kind)) {
        auto statements = scheduler::vendorJobStatements(kind, request);
        for (auto &statement : statements)
            if (!statement.endsWith(';')) statement += ';';
        return statements.join("\n\n");
    }
    if (request.action != Action::Save)
        return controlSql(kind, request.action, request.selected);
    const auto &old = request.selected;
    if (!old.key.isEmpty() && !old.editable)
        fail("该任务使用当前表单无法编辑的步骤或调度方式。");
    requireJobFields(kind, request.draft, old.key.isEmpty());
    if (supportsPgCron(kind))
        return pgSave(kind, old, request.draft);
    if (kind == Kind::Oracle)
        return oracleSave(old, request.draft);
    return agentSave(old, request.draft);
}

ScheduledJobResult runScheduledJobRequest(Database &db, const ConnectionProfile &profile,
                                          const ScheduledJobRequest &request, const Cancellation &cancel) {
    const auto kind = profile.driver;
    if (!supportsScheduledJobs(kind))
        fail("当前数据库没有受支持的调度任务入口。");
    const bool vendor = scheduler::hasVendorAdapter(kind);
    const auto read = [&](const ScheduledJob &selected) {
        return vendor ? scheduler::readVendorJobs(db, kind, selected, cancel) : readJobs(db, kind, selected, cancel);
    };
    if (request.action == Action::List || request.action == Action::Read)
        return read(request.action == Action::Read ? request.selected : ScheduledJob{});
    if (profile.readOnly)
        fail("只读连接无法修改调度任务。");
    if (request.action == Action::Save && !request.selected.key.isEmpty()) {
        const auto current = read(request.selected);
        if (changesCompared(current.jobs.front()) != changesCompared(request.selected))
            fail("任务已在服务器上修改，请重新打开后再保存。");
    }
    if (vendor) {
        scheduledJobSql(kind, request);
        scheduler::applyVendorJob(db, kind, request, cancel);
        return {};
    }
    const auto statement = scheduledJobSql(kind, request);
    if (!statement.isEmpty()) {
        const auto result = execute(db, statement, cancel);
        if (supportsPgCron(kind) && request.action == Action::Remove && !flag(result.rows.value(0).value(0)))
            fail("未删除任务，请刷新列表后重试。");
    }
    return {};
}

} // namespace navidog
