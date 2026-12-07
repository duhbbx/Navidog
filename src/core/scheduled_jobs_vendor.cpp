#include "scheduled_jobs_vendor.hpp"

#include "quesail/catalog.hpp"

#include <QDateTime>
#include <QRegularExpression>
#include <stdexcept>

namespace quesail::scheduler {
namespace {
using Kind = DatabaseKind;
using Action = ScheduledJobAction;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString quoted(QString value, bool postgres = false) {
    value.replace("'", "''");
    if (postgres) value.replace("\\", "\\\\");
    return (postgres ? QString("E'") : QString("'")) + value + "'";
}

QString optional(const QString &value, bool postgres = false) {
    return value.isEmpty() ? QString("NULL") : quoted(value, postgres);
}

QString call(const QString &procedure, const QStringList &args) {
    return "CALL " + procedure + "(" + args.join(", ") + ")";
}

QString flag(bool value) { return value ? "TRUE" : "FALSE"; }
QString bit(bool value) { return value ? "1" : "0"; }

bool isTrue(const QString &value) {
    return QStringList{"1", "t", "true", "yes", "y"}.contains(value, Qt::CaseInsensitive);
}

QString timestamp(const QString &value, bool zoned = false, bool allowFraction = false) {
    if (value.isEmpty()) return "NULL";
    const auto date = QDate::fromString(value.left(10), Qt::ISODate);
    const auto time = QTime::fromString(value.mid(11, 8), "HH:mm:ss");
    static const QRegularExpression zone("^[+-](?:0[0-9]|1[0-4]):[0-5][0-9]$");
    static const QRegularExpression fraction(R"(^\.[0-9]{1,6}$)");
    const bool validLength = value.size() == (zoned ? 26 : 19) ||
        (allowFraction && fraction.match(value.mid(19)).hasMatch());
    if (!date.isValid() || !time.isValid() || !validLength || value.at(10) != ' ' ||
        (zoned && (value.at(19) != ' ' || !zone.match(value.mid(20)).hasMatch())))
        fail(zoned ? "请输入 YYYY-MM-DD HH:mm:ss +HH:mm 格式的时间。" : "请输入 YYYY-MM-DD HH:mm:ss 格式的时间。");
    return zoned ? "TO_TIMESTAMP_TZ(" + quoted(value) + ", 'YYYY-MM-DD HH24:MI:SS TZH:TZM')"
                 : "TIMESTAMP(" + quoted(value) + ")";
}

void bounded(const QString &value, int bytes, const QString &label, bool required = false) {
    if ((required && value.trimmed().isEmpty()) || value.toUtf8().size() > bytes || value.contains(QChar::Null))
        fail(QString("%1需要有效内容，长度上限为 %2 字节。").arg(label).arg(bytes));
}

void nameOf(const QString &value, int bytes = 128) { bounded(value, bytes, "任务名称", true); }

QString oracleIdentity(const ScheduledJob &job) {
    const auto name = quoteIdentifier(job.name, Kind::OceanBaseOracle);
    return quoted(job.owner.isEmpty() ? name : quoteIdentifier(job.owner, Kind::OceanBaseOracle) + '.' + name);
}

QString oracleBlock(const QStringList &statements) {
    return "BEGIN\n  " + statements.join(";\n  ") + ";\nEND;";
}

QStringList oceanBaseOracleSave(const ScheduledJob &old, const ScheduledJob &job) {
    const bool creating = old.key.isEmpty();
    bounded(job.body, 4000, "PL/SQL 内容", true);
    bounded(job.schedule, 2000, "重复规则");
    bounded(job.comment, 240, "注释");
    if (job.startAt.isEmpty() && job.schedule.isEmpty()) fail("单次执行的任务需要开始时间。");
    const auto start = timestamp(job.startAt, true);
    const auto end = timestamp(job.endAt, true);
    if (creating) {
        static const QRegularExpression regularName("^[A-Za-z][A-Za-z0-9_$#]{0,29}$");
        if (!regularName.match(job.name).hasMatch()) fail("任务名称须以英文字母开头，最多 30 个字符。");
        ScheduledJob newJob = job;
        newJob.name = job.name.toUpper();
        return {oracleBlock({"DBMS_SCHEDULER.CREATE_JOB(\n    job_name => " + oracleIdentity(newJob) +
            ",\n    job_type => 'PLSQL_BLOCK',\n    job_action => " + quoted(job.body) +
            ",\n    start_date => " + start + ",\n    repeat_interval => " + optional(job.schedule) +
            ",\n    end_date => " + end + ",\n    enabled => " + flag(job.enabled) +
            ",\n    auto_drop => " + flag(!job.preserve) + ",\n    comments => " + optional(job.comment) + ")"})};
    }

    QStringList statements;
    const auto change = [&](const QString &attribute, const QString &value) {
        statements << "DBMS_SCHEDULER.SET_ATTRIBUTE(" + oracleIdentity(old) + ", " + quoted(attribute) + ", " + value + ")";
    };
    if (old.body != job.body) change("job_action", quoted(job.body));
    if (old.schedule != job.schedule) change("repeat_interval", optional(job.schedule));
    if (old.startAt != job.startAt) change("start_date", start);
    if (old.endAt != job.endAt) change("end_date", end);
    if (old.comment != job.comment) change("comments", optional(job.comment));
    if (old.preserve != job.preserve) change("auto_drop", quoted(flag(!job.preserve)));
    return statements.isEmpty() ? QStringList{} : QStringList{oracleBlock(statements)};
}

QStringList db2Save(const ScheduledJob &old, const ScheduledJob &job) {
    bounded(job.schedule, 1024, "Cron 表达式");
    bounded(job.comment, 254, "注释");
    if (job.maxInvocations < -1) fail("最大执行次数无效。");
    if (job.schedule.isEmpty() && job.startAt.isEmpty()) fail("单次执行的任务需要开始时间。");
    const auto start = timestamp(job.startAt, false, true);
    const auto end = timestamp(job.endAt, false, true);
    if (!job.startAt.isEmpty() && !job.endAt.isEmpty() && job.startAt > job.endAt)
        fail("结束时间不能早于开始时间。");
    const auto runs = job.maxInvocations < 0 || job.schedule.isEmpty() ? QString("NULL") : QString::number(job.maxInvocations);
    QStringList args{quoted(job.name), start, end, runs, optional(job.schedule)};
    if (old.key.isEmpty()) {
        bounded(job.programSchema, 128, "存储过程 Schema", true);
        bounded(job.program, 128, "存储过程名称", true);
        bounded(job.body, 32672, "参数查询");
        args << quoted(job.programSchema) << quoted(job.program) << optional(job.body) << "NULL" << optional(job.comment);
        return {call("SYSPROC.ADMIN_TASK_ADD", args)};
    }
    if (old.program != job.program || old.programSchema != job.programSchema || old.body != job.body)
        fail("Db2 的现有任务只支持修改计划、执行次数和注释。");
    if (old.schedule == job.schedule && old.startAt == job.startAt && old.endAt == job.endAt &&
        old.maxInvocations == job.maxInvocations && old.comment == job.comment) return {};
    args << "NULL" << optional(job.comment);
    return {call("SYSPROC.ADMIN_TASK_UPDATE", args)};
}

QStringList kingbaseSave(const ScheduledJob &job) {
    nameOf(job.name, 63);
    bounded(job.program, 63, "已有调度程序名称", true);
    bounded(job.schedule, 63, "已有计划名称", true);
    bounded(job.comment, 512, "注释");
    // CREATE_JOB references server-owned objects; connection strings are not needed.
    return {call("DBMS_SCHEDULER.CREATE_JOB", {quoted(job.name, true), quoted(job.program, true),
        quoted(job.schedule, true), "'Routine Maintenance'", flag(job.enabled), "TRUE", optional(job.comment, true)})};
}

QString damengSchedule(const QString &procedure, const QString &name, const QString &schedule, const ScheduledJob &job) {
    timestamp(job.startAt);
    if (job.startAt.isEmpty()) fail("请输入开始时间。");
    if (!job.once && (job.intervalDays < 1 || job.intervalDays > 100)) fail("达梦的按天间隔须为 1 到 100 天。");
    if (!job.once && !job.endAt.isEmpty() && (!QDate::fromString(job.endAt, Qt::ISODate).isValid() ||
        job.endAt.size() != 10 || job.endAt <= job.startAt.left(10))) fail("结束日期须晚于开始日期。");
    return call(procedure, {name, schedule, "1", job.once ? "0" : "1",
        job.once ? "0" : QString::number(job.intervalDays), "0", "0",
        job.once ? QString("NULL") : quoted(job.startAt.mid(11)),
        "NULL", quoted(job.once ? job.startAt : job.startAt.left(10)),
        job.once ? QString("NULL") : optional(job.endAt), "NULL"});
}

QString damengStep(const QString &procedure, const QString &name, const QString &step, const QString &body) {
    return call(procedure, {name, step, "0", quoted(body), "1", "1", "0", "0", "NULL", "0"});
}

QStringList damengSave(const ScheduledJob &old, const ScheduledJob &job) {
    const bool creating = old.key.isEmpty();
    static const QRegularExpression identifier("^[A-Za-z_][A-Za-z0-9_$-]{0,127}$");
    if (!identifier.match(job.name).hasMatch()) fail("请输入有效的达梦作业名称，最多 128 个字符。");
    bounded(job.body, 256 * 1024, "SQL 内容", true);
    bounded(job.comment, 500, "注释");
    const auto name = quoted(job.name);
    const auto start = call("SP_JOB_CONFIG_START", {name});
    const auto commit = call("SP_JOB_CONFIG_COMMIT", {name});
    if (creating) {
        QStringList statements{call("SP_CREATE_JOB", {name, "0", "0", "''", "0", "0", "''", "0", optional(job.comment)}),
            start, damengStep("SP_ADD_JOB_STEP", name, "'QUESAIL_SQL'", job.body),
            damengSchedule("SP_ADD_JOB_SCHEDULE", name, "'QUESAIL_PLAN'", job), commit};
        if (job.enabled) statements << call("SP_ENABLE_JOB", {name, "1"});
        return statements;
    }

    QStringList changes;
    if (job.comment != old.comment) fail("现有达梦任务的注释随原始作业配置保留。");
    if (job.body != old.body) changes << damengStep("SP_ALTER_JOB_STEP", name, quoted(old.stepName), job.body);
    if (job.startAt != old.startAt || job.endAt != old.endAt || job.once != old.once ||
        (!job.once && job.intervalDays != old.intervalDays))
        changes << damengSchedule("SP_ALTER_JOB_SCHEDULE", name, quoted(old.scheduleName), job);
    if (changes.isEmpty()) return {};
    QStringList statements;
    if (old.enabled) statements << call("SP_ENABLE_JOB", {name, "0"});
    statements << start << changes << commit;
    if (old.enabled) statements << call("SP_ENABLE_JOB", {name, "1"});
    return statements;
}

QueryResult query(Database &db, const QString &sql, const Cancellation &cancel, int rows) {
    if (cancel->load()) fail("操作已停止。");
    QueryLimits limits;
    limits.maxRows = rows;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 256 * 1024;
    limits.rejectInvalidTextEncoding = true;
    return db.executeDefinition(sql, limits, cancel);
}

QueryResult checked(QueryResult result) {
    if (result.cancelled) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

QString field(const QueryResult &result, const QVector<QVariant> &row, const QString &name) {
    for (qsizetype i = 0; i < result.columns.size(); ++i)
        if (result.columns.at(i).compare(name, Qt::CaseInsensitive) == 0) return row.value(i).toString();
    return {};
}

bool undefinedView(const QString &error) {
    return error.contains("SQL0204N", Qt::CaseInsensitive) || error.contains("42704") ||
        error.contains("ORA-00942", Qt::CaseInsensitive) || error.contains("42P01") ||
        error.contains("does not exist", Qt::CaseInsensitive);
}

QString seconds(QString text) {
    if (text.size() > 10) text[10] = ' ';
    // Catalog timestamps have a fixed format; preserve a nonzero fractional part so the form can reject it.
    if (text.size() > 19 && text.mid(19).remove('.').remove('0').isEmpty()) text.truncate(19);
    return text;
}

QString listSql(Kind kind, const ScheduledJob &old, bool details) {
    switch (kind) {
    case Kind::Dameng:
        return details ? "SELECT * FROM SYSJOB.SYSJOBS WHERE NAME = " + quoted(old.name) :
            QString("SELECT ID, NAME, USERNAME, ENABLE FROM SYSJOB.SYSJOBS ORDER BY NAME");
    case Kind::Db2:
        return details ? "SELECT NAME, TASKID, OWNER, "
            "VARCHAR_FORMAT(BEGIN_TIME, 'YYYY-MM-DD HH24:MI:SS.FF6') AS BEGIN_TIME, "
            "VARCHAR_FORMAT(END_TIME, 'YYYY-MM-DD HH24:MI:SS.FF6') AS END_TIME, MAX_INVOCATIONS, SCHEDULE, "
            "PROCEDURE_SCHEMA, PROCEDURE_NAME, PROCEDURE_INPUT, OPTIONS, UPDATE_TIME, REMARKS "
            "FROM SYSTOOLS.ADMIN_TASK_LIST WHERE NAME = " + quoted(old.name) :
            QString("SELECT NAME, TASKID, OWNER, MAX_INVOCATIONS, SCHEDULE FROM SYSTOOLS.ADMIN_TASK_LIST ORDER BY NAME");
    case Kind::Kingbase:
        return details ? "SELECT JOB_NAME, PROGRAM_NAME, SCHEDULE_NAME, ENABLED, STATE, NEXT_RUN_DATE, "
            "REPEAT_INTERVAL, JOB_ACTION, COMMENTS, START_DATE, END_DATE FROM KDB_SCHEDULE.ALL_SCHEDULER_JOBS WHERE JOB_NAME = " + quoted(old.name, true) :
            QString("SELECT JOB_NAME, PROGRAM_NAME, SCHEDULE_NAME, ENABLED, STATE, NEXT_RUN_DATE, REPEAT_INTERVAL "
                    "FROM KDB_SCHEDULE.ALL_SCHEDULER_JOBS ORDER BY JOB_NAME");
    case Kind::OceanBaseOracle:
        if (details) return "SELECT j.*, TO_CHAR(j.START_DATE, 'YYYY-MM-DD HH24:MI:SS TZH:TZM') QUESAIL_START, "
            "TO_CHAR(j.END_DATE, 'YYYY-MM-DD HH24:MI:SS TZH:TZM') QUESAIL_END "
            "FROM ALL_SCHEDULER_JOBS j WHERE OWNER = " + quoted(old.owner) + " AND JOB_NAME = " + quoted(old.name);
        return "SELECT OWNER, JOB_NAME, ENABLED, STATE, NEXT_RUN_DATE, REPEAT_INTERVAL "
               "FROM ALL_SCHEDULER_JOBS ORDER BY OWNER, JOB_NAME";
    default: return {};
    }
}

void damengDetails(Database &db, ScheduledJob &job, const QString &id, const Cancellation &cancel) {
    bool ok = false;
    const auto jobId = id.toLongLong(&ok);
    if (!ok || jobId < 0) fail("达梦未返回有效的作业编号。");
    const auto byId = " WHERE JOBID = " + QString::number(jobId);
    const auto steps = checked(query(db, "SELECT * FROM SYSJOB.SYSJOBSTEPS" + byId, cancel, 2));
    const auto plans = checked(query(db, "SELECT * FROM SYSJOB.SYSJOBSCHEDULES" + byId, cancel, 2));
    job.editable = false;
    if (steps.rows.isEmpty() || plans.rows.isEmpty()) return;

    const auto &step = steps.rows.front();
    const auto &plan = plans.rows.front();
    job.body = field(steps, step, "COMMAND");
    job.stepName = field(steps, step, "NAME");
    job.scheduleName = field(plans, plan, "NAME");
    const auto type = field(plans, plan, "TYPE");
    job.once = type == "0";
    job.intervalDays = job.once ? 1 : field(plans, plan, "FREQ_INTERVAL").toInt();
    const auto starts = seconds(field(plans, plan, "DURING_START_DATE"));
    if (job.once) job.startAt = starts;
    else job.startAt = starts.left(10) + ' ' + field(plans, plan, "STARTTIME").left(8);
    job.endAt = field(plans, plan, "DURING_END_DATE").left(10);
    // Only rewrite steps and schedules whose complete shape was created by this editor.
    job.editable = steps.rows.size() == 1 && plans.rows.size() == 1 && !steps.truncated && !plans.truncated &&
        !steps.cellTruncated && !plans.cellTruncated && job.stepName.compare("QUESAIL_SQL", Qt::CaseInsensitive) == 0 &&
        job.scheduleName.compare("QUESAIL_PLAN", Qt::CaseInsensitive) == 0 && field(steps, step, "TYPE") == "0" &&
        field(steps, step, "SUCC_ACTION") == "1" && field(steps, step, "FAIL_ACTION") == "1" &&
        field(steps, step, "RETRY_ATTEMPTS") == "0" && field(steps, step, "RETRY_INTERVAL") == "0" &&
        field(steps, step, "OUTPUT_FILE_PATH").isEmpty() &&
        (job.once || type == "1") && isTrue(field(plans, plan, "ENABLE")) &&
        field(plans, plan, "FREQ_MINUTE_INTERVAL") == "0" && field(plans, plan, "ENDTIME").isEmpty();
}

} // namespace

bool hasVendorAdapter(DatabaseKind kind) {
    return kind == Kind::Dameng || kind == Kind::Kingbase || kind == Kind::Db2 || kind == Kind::OceanBaseOracle;
}

QStringList vendorJobStatements(DatabaseKind kind, const ScheduledJobRequest &request) {
    const auto &old = request.selected;
    const auto &job = request.draft;
    if (request.action == Action::Save) {
        nameOf(job.name);
        if (!old.key.isEmpty() && (!old.editable || old.name != job.name))
            fail("此任务的定义或名称无法在表单中修改。");
        switch (kind) {
        case Kind::Dameng: return damengSave(old, job);
        case Kind::Kingbase: return kingbaseSave(job);
        case Kind::Db2: return db2Save(old, job);
        case Kind::OceanBaseOracle: return oceanBaseOracleSave(old, job);
        default: return {};
        }
    }

    nameOf(old.name);
    const bool remove = request.action == Action::Remove;
    const bool enable = request.action == Action::Enable;
    const auto name = quoted(old.name, kind == Kind::Kingbase);
    switch (kind) {
    case Kind::Dameng: return {remove ? call("SP_DROP_JOB", {name}) : call("SP_ENABLE_JOB", {name, bit(enable)})};
    case Kind::Kingbase:
        return {call(remove ? "DBMS_SCHEDULER.DROP_JOB" : enable ? "DBMS_SCHEDULER.ENABLE" :
            "DBMS_SCHEDULER.DISABLE", {name})};
    case Kind::Db2:
        if (!remove) fail("Db2 使用任务计划和最大执行次数控制执行。");
        return {call("SYSPROC.ADMIN_TASK_REMOVE", {name, "NULL"})};
    case Kind::OceanBaseOracle:
        return {oracleBlock({(remove ? QString("DBMS_SCHEDULER.DROP_JOB(") : enable ? QString("DBMS_SCHEDULER.ENABLE(") :
            QString("DBMS_SCHEDULER.DISABLE(")) + oracleIdentity(old) + ")"})};
    default: return {};
    }
}

ScheduledJobResult readVendorJobs(Database &db, Kind kind, const ScheduledJob &old, const Cancellation &cancel) {
    const bool details = !old.key.isEmpty();
    const auto sql = listSql(kind, old, details);
    const auto maxRows = details ? 2 : 500;
    auto rows = query(db, sql, cancel, maxRows);
    if (kind == Kind::Db2 && !details && undefinedView(rows.error)) {
        const auto routines = checked(query(db, "SELECT 1 FROM SYSCAT.ROUTINES WHERE ROUTINESCHEMA = 'SYSPROC' "
            "AND ROUTINENAME = 'ADMIN_TASK_ADD' FETCH FIRST 1 ROW ONLY", cancel, 1));
        if (!routines.rows.isEmpty()) return {};
    }
    if (kind == Kind::OceanBaseOracle && undefinedView(rows.error)) {
        auto alternate = sql;
        alternate.replace("FROM ALL_SCHEDULER_JOBS", "FROM SYS.DBA_SCHEDULER_JOBS");
        rows = query(db, alternate, cancel, maxRows);
    }
    if (kind == Kind::Dameng && (undefinedView(rows.error) ||
        rows.error.contains("invalid table or view name", Qt::CaseInsensitive) || rows.error.contains("无效的表或视图名")))
        fail("无法读取 SYSJOB 作业表，请确认达梦作业环境已初始化且当前账户具备访问权限。\n" + rows.error);
    if (kind == Kind::Kingbase && undefinedView(rows.error))
        fail("当前数据库未提供 KingbaseES Scheduler 视图，请确认已安装并加载 kdb_schedule。\n" + rows.error);
    rows = checked(std::move(rows));
    if (details && (rows.rows.size() != 1 || rows.truncated || rows.cellTruncated))
        fail("找不到任务，权限不足，或任务定义超出读取范围。");

    ScheduledJobResult output;
    output.truncated = rows.truncated || rows.cellTruncated;
    for (const auto &row : rows.rows) {
        const auto get = [&](const QString &name) { return field(rows, row, name); };
        ScheduledJob job;
        if (kind == Kind::Dameng) {
            job.name = get("NAME");
            job.owner = get("USERNAME");
            job.enabled = isTrue(get("ENABLE"));
            job.key = get("ID");
            if (details) {
                job.comment = get("DESCRIBE");
                damengDetails(db, job, job.key, cancel);
            }
        } else if (kind == Kind::Db2) {
            job.name = get("NAME");
            job.key = get("TASKID");
            job.owner = get("OWNER");
            job.schedule = get("SCHEDULE");
            const auto runs = get("MAX_INVOCATIONS");
            job.maxInvocations = runs.isEmpty() ? -1 : runs.toInt();
            job.state = job.maxInvocations == 0 ? "执行次数为 0" : "按计划调度";
            job.startAt = seconds(get("BEGIN_TIME"));
            job.endAt = seconds(get("END_TIME"));
            job.program = get("PROCEDURE_NAME");
            job.programSchema = get("PROCEDURE_SCHEMA");
            job.body = get("PROCEDURE_INPUT");
            job.comment = get("REMARKS");
            job.revision = get("UPDATE_TIME");
            job.editable = get("OPTIONS").isEmpty();
        } else {
            job.name = get("JOB_NAME");
            job.key = job.name;
            job.owner = get("OWNER");
            job.enabled = isTrue(get("ENABLED"));
            job.state = get("STATE");
            job.nextRun = get("NEXT_RUN_DATE");
            job.schedule = get("REPEAT_INTERVAL");
            job.body = get("JOB_ACTION");
            job.comment = get("COMMENTS");
            job.program = get("PROGRAM_NAME");
            job.scheduleName = get("SCHEDULE_NAME");
            if (kind == Kind::Kingbase) {
                if (details || job.schedule.isEmpty()) job.schedule = job.scheduleName;
                job.startAt = seconds(get("START_DATE"));
                job.endAt = seconds(get("END_DATE"));
                job.editable = false;
            } else {
                job.startAt = get("QUESAIL_START");
                job.endAt = get("QUESAIL_END");
                job.preserve = !isTrue(get("AUTO_DROP"));
                const auto type = get("SCHEDULE_TYPE");
                job.editable = get("JOB_TYPE") == "PLSQL_BLOCK" && job.program.isEmpty() &&
                    job.scheduleName.isEmpty() && get("DESTINATION").isEmpty() &&
                    (type.isEmpty() || type == "ONCE" || type == "CALENDAR");
            }
        }
        output.jobs << job;
    }
    return output;
}

void applyVendorJob(Database &db, Kind kind, const ScheduledJobRequest &request, const Cancellation &cancel) {
    const auto statements = vendorJobStatements(kind, request);
    if (request.action != Action::Save && (kind == Kind::Dameng || kind == Kind::Db2)) {
        const auto current = readVendorJobs(db, kind, request.selected, cancel);
        if (current.jobs.front().key != request.selected.key)
            fail("任务已被其他连接替换，请刷新列表后重试。");
    }
    const bool damengSave = kind == Kind::Dameng && request.action == Action::Save;
    int completed = 0;
    try {
        for (const auto &statement : statements) {
            checked(query(db, statement, cancel, 2));
            ++completed;
        }
    } catch (const std::exception &error) {
        if (!damengSave || completed == 0) throw;
        if (!request.selected.key.isEmpty())
            fail(QString::fromUtf8(error.what()) + "\n达梦的部分作业配置可能已提交，请刷新列表后检查作业。");
        try {
            checked(query(db, call("SP_DROP_JOB", {quoted(request.draft.name)}), cancellation(), 2));
        } catch (const std::exception &cleanup) {
            fail(QString::fromUtf8(error.what()) + "\n清理未完成的达梦作业失败：" + QString::fromUtf8(cleanup.what()));
        }
        throw;
    }
}

} // namespace quesail::scheduler
