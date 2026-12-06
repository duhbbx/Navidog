#include "navidog/mysql_event_design.hpp"
#include "navidog/analytical_jdbc.hpp"
#include "dolt_catalog.hpp"
#include "navidog/sql/compiler/compiler.hpp"
#include "navidog/sql.hpp"
#include <QDate>
#include <QRegularExpression>
#include <QTime>
#include <QVersionNumber>
#include <stdexcept>

namespace navidog {
namespace {

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

void checkDriver(DatabaseKind kind) {
    if (!supportsMysqlEvents(kind))
        fail("当前数据库没有 MySQL 兼容事件接口。");
}

QString literal(QString value, const QString &sqlMode) {
    if (!sqlMode.split(',').contains("NO_BACKSLASH_ESCAPES", Qt::CaseInsensitive))
        value.replace("\\", "\\\\");
    value.replace("'", "''");
    return "'" + value + "'";
}

QString pgEventLiteral(const QString &value) {
    return "E" + literal(value, {});
}

QString hexText(const QString &text) {
    return "CONVERT(X'" + QString::fromLatin1(text.toUtf8().toHex()) + "' USING utf8mb4)";
}

QString qualified(const QString &database, const QString &name, DatabaseKind kind) {
    return quoteIdentifier(database, kind) + "." + quoteIdentifier(name, kind);
}

QString definerSql(const QString &definer, DatabaseKind kind) {
    const auto separator = definer.lastIndexOf('@');
    if (separator < 0) {
        if (kind == DatabaseKind::MariaDB && !definer.isEmpty())
            return quoteIdentifier(definer, kind);
        fail("无法识别事件的定义者。");
    }
    return quoteIdentifier(definer.left(separator), kind) + '@' +
           quoteIdentifier(definer.mid(separator + 1), kind);
}

auto scheduleFields(const MysqlEventDraft &draft) {
    if (draft.schedule == MysqlEventSchedule::Once)
        return std::make_tuple(draft.schedule, draft.executeAt, QString{}, QString{}, QString{});
    return std::make_tuple(draft.schedule, draft.interval, draft.unit, draft.starts, draft.ends);
}

auto definitionFields(const MysqlEventDefinition &definition) {
    const auto &draft = definition.draft;
    return std::make_tuple(draft.name, draft.body, draft.comment, scheduleFields(draft), draft.preserve,
                           draft.status, definition.definer, definition.timeZone, definition.sqlMode);
}

QString eventTime(const QString &value, const QString &label, bool required) {
    const auto text = value.trimmed();
    if (text.isEmpty() && !required)
        return {};
    if (text.size() != 19 || text[10] != ' ' ||
        !QDate::fromString(text.left(10), Qt::ISODate).isValid() ||
        !QTime::fromString(text.mid(11), "HH:mm:ss").isValid()) {
        fail(label + "格式为 YYYY-MM-DD HH:mm:ss。");
    }
    return "'" + text + "'";
}

QString scheduleSql(DatabaseKind kind, const MysqlEventDraft &draft) {
    if (draft.schedule == MysqlEventSchedule::Once)
        return "ON SCHEDULE AT " + eventTime(draft.executeAt, "执行时间", true);

    if (!mysqlEventUnits(kind).contains(draft.unit))
        fail("请选择有效的间隔单位。");
    const auto interval = draft.interval.trimmed();
    const bool compound = draft.unit.contains('_');
    static const QRegularExpression simplePattern("^[0-9]{1,18}$");
    static const QRegularExpression compoundPattern("^[0-9]+(?:[ :\\-][0-9]+){0,3}$");
    static const QRegularExpression nonZero("[1-9]");
    if (interval.size() > 32 || !(compound ? compoundPattern : simplePattern).match(interval).hasMatch() ||
        !nonZero.match(interval).hasMatch()) {
        fail(compound ? "请输入有效的复合间隔值，例如 DAY_HOUR 可填写 2 03。"
                      : "间隔值必须是大于 0 的整数。");
    }
    const auto starts = eventTime(draft.starts, "开始时间", false);
    const auto ends = eventTime(draft.ends, "结束时间", false);
    if (!starts.isEmpty() && !ends.isEmpty() && ends <= starts)
        fail("结束时间必须晚于开始时间。");

    QString unit = draft.unit;
    if (usesGaussEvents(kind))
        unit.replace("_", " TO ");
    auto sql = "ON SCHEDULE EVERY " + (compound ? "'" + interval + "'" : interval) + ' ' + unit;
    if (!starts.isEmpty())
        sql += "\n  STARTS " + starts;
    if (!ends.isEmpty())
        sql += "\n  ENDS " + ends;
    return sql;
}

QueryResult checked(Database &db, const QString &sql, const Cancellation &cancel,
                    const QVector<QVariant> &parameters = {}, int maxRows = 2) {
    if (cancel->load())
        fail("操作已停止。");
    QueryLimits limits;
    limits.maxRows = maxRows;
    limits.maxBytes = limits.maxCellBytes = 1024 * 1024;
    limits.rejectInvalidTextEncoding = true;
    auto result = db.executeDefinition(sql, limits, cancel, parameters);
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.cancelled)
        fail("操作已停止。");
    if (result.truncated || result.cellTruncated)
        fail("事件定义超过可编辑大小。");
    return result;
}

MysqlEventDefinition readGaussEvent(Database &db, const ConnectionProfile &profile, const QString &name,
                                   const QString &schema, const Cancellation &cancel) {
    const auto compatibility = checked(db, "SHOW sql_compatibility", cancel);
    if (compatibility.rows.value(0).value(0).toString().compare("B", Qt::CaseInsensitive))
        fail("事件需要在 B 兼容模式数据库中管理。");
    const auto settings = checked(db, "SELECT current_schema(), current_setting('TimeZone')", cancel);
    MysqlEventDefinition definition;
    definition.database = profile.database;
    definition.schema = schema.isEmpty() ? settings.rows.value(0).value(0).toString() : schema;
    definition.timeZone = settings.rows.value(0).value(1).toString();
    if (definition.schema.isEmpty())
        fail("请先选择事件所在的 Schema。");
    if (name.isEmpty())
        return definition;

    const auto list = checked(db, "SHOW EVENTS IN " + quoteIdentifier(definition.schema, profile.driver) +
                              " WHERE job_name = " + pgEventLiteral(name), cancel);
    if (list.rows.size() != 1)
        fail("找不到事件，或当前账号无法查看事件。");
    const auto &row = list.rows.front();
    const auto field = [&](const QString &label) {
        for (qsizetype i = 0; i < list.columns.size(); ++i)
            if (list.columns[i].compare(label, Qt::CaseInsensitive) == 0) return row.value(i).toString();
        return QString{};
    };
    const auto match = checked(db, "SELECT p.what, "
        "(SELECT attribute_value FROM pg_catalog.gs_job_attribute WHERE job_name = j.job_name AND attribute_name = 'comments'), "
        "(SELECT attribute_value FROM pg_catalog.gs_job_attribute WHERE job_name = j.job_name AND attribute_name = 'auto_drop') "
        "FROM pg_catalog.pg_job j JOIN pg_catalog.pg_job_proc p ON p.job_id = j.job_id "
        "WHERE j.dbname = current_database() AND j.nspname = " + pgEventLiteral(definition.schema) +
        " AND j.job_name = " + pgEventLiteral(name), cancel);
    if (match.rows.size() != 1)
        fail("服务器未返回可编辑的事件定义。");

    auto &draft = definition.draft;
    draft.name = name;
    draft.body = match.rows.front().value(0).toString();
    draft.comment = match.rows.front().value(1).toString();
    const auto autoDrop = match.rows.front().value(2).toString().toLower();
    draft.preserve = autoDrop != "true" && autoDrop != "t";
    definition.definer = field("priv_user");
    if (definition.definer.isEmpty() || draft.body.trimmed().isEmpty())
        fail("服务器未返回事件内容或执行者。");
    const auto enabled = field("enable").toLower();
    draft.status = enabled == "t" || enabled == "true" ? MysqlEventStatus::Enabled : MysqlEventStatus::Disabled;
    const auto interval = field("interval").trimmed();
    const auto start = field("start_date");
    if (interval.isEmpty() || interval.compare("null", Qt::CaseInsensitive) == 0) {
        draft.schedule = MysqlEventSchedule::Once;
        draft.executeAt = start;
    } else {
        static const QRegularExpression syntax(R"event(^interval\s*'([^']+)'\s*([a-z]+(?:\s+to\s+[a-z]+)?)$)event",
                                                QRegularExpression::CaseInsensitiveOption);
        const auto values = syntax.match(interval);
        if (!values.hasMatch())
            fail("此事件的计划表达式无法在表单中编辑。");
        draft.interval = values.captured(1);
        draft.unit = values.captured(2).simplified().toUpper().replace(" TO ", "_");
        draft.starts = start;
        draft.ends = field("end_date");
        if (draft.ends == "4000-01-01 00:00:00" || draft.ends == "3999-12-31 16:00:00")
            draft.ends.clear();
    }
    return definition;
}

} // namespace

bool supportsMysqlEvents(DatabaseKind kind) {
    return usesStandardMySqlDialect(kind) || kind == DatabaseKind::MariaDB ||
           kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbXStandard || kind == DatabaseKind::GreatSql ||
           kind == DatabaseKind::OceanBase || kind == DatabaseKind::Dolt || kind == DatabaseKind::GBase8a || usesGaussEvents(kind);
}

bool usesGaussEvents(DatabaseKind kind) {
    return kind == DatabaseKind::OpenGauss || kind == DatabaseKind::GaussDb;
}

bool supportsMysqlEventServer(DatabaseKind kind, const QString &serverVersion) {
    if (kind == DatabaseKind::OceanBase)
        return QVersionNumber::fromString(distributedMySqlVersionNumber(kind, serverVersion)) >= QVersionNumber(4, 6, 3);
    return supportsMysqlEvents(kind);
}

QStringList mysqlEventUnits(DatabaseKind kind) {
    if (kind == DatabaseKind::OceanBase)
        return {"YEAR", "MONTH", "DAY", "HOUR", "MINUTE", "SECOND"};
    using sql::compiler::IntervalUnit;
    QStringList units;
    for (int i = int(IntervalUnit::Year); i <= int(IntervalUnit::MinuteSecond); ++i) {
        const auto unit = static_cast<IntervalUnit>(i);
        if (unit != IntervalUnit::Microsecond &&
            (!usesGaussEvents(kind) || (unit != IntervalUnit::Week && unit != IntervalUnit::Quarter)))
            units.push_back(QString::fromLatin1(sql::compiler::intervalUnitName(unit)));
    }
    return units;
}

QString mysqlEventSql(DatabaseKind kind, const MysqlEventDefinition &before, const MysqlEventDraft &draft) {
    checkDriver(kind);
    const auto &old = before.draft;
    const bool creating = old.name.isEmpty();
    if (before.database.isEmpty() || draft.name.trimmed().isEmpty() || draft.name.toUcs4().size() > 64 ||
        draft.name.contains(QChar::Null) || draft.name.back().isSpace()) {
        fail("请输入有效的事件名称，最多 64 个字符。");
    }
    const auto body = draft.body.trimmed();
    if (body.isEmpty() || body.contains(QChar::Null) || body.toUtf8().size() > 1024 * 1024)
        fail("请输入事件内容，长度上限为 1 MiB。");
    const bool gbase = kind == DatabaseKind::GBase8a;
    if ((gbase ? draft.comment.toUtf8().size() : draft.comment.toUcs4().size()) > 64 || draft.comment.contains(QChar::Null))
        fail(gbase ? "GBase 8a 的事件注释最多可输入 64 字节。" : "事件注释最多可输入 64 个字符。");

    QStringList changes;
    if (creating || scheduleFields(draft) != scheduleFields(old))
        changes << scheduleSql(kind, draft);
    if (creating || draft.preserve != old.preserve)
        changes << (draft.preserve ? "ON COMPLETION PRESERVE" : "ON COMPLETION NOT PRESERVE");
    if (!creating && draft.name != old.name) {
        const auto newName = usesGaussEvents(kind) || kind == DatabaseKind::OceanBase || kind == DatabaseKind::Dolt
            ? quoteIdentifier(draft.name, kind) : qualified(before.database, draft.name, kind);
        changes << "RENAME TO " + newName;
    }
    if (creating || draft.status != old.status) {
        switch (draft.status) {
        case MysqlEventStatus::Enabled: changes << "ENABLE"; break;
        case MysqlEventStatus::Disabled: changes << "DISABLE"; break;
        case MysqlEventStatus::ReplicaDisabled:
            if (usesGaussEvents(kind) || kind == DatabaseKind::OceanBase || kind == DatabaseKind::Dolt || gbase)
                fail("当前数据库不支持单独在副本上停用事件。");
            changes << (before.replicaKeyword ? "DISABLE ON REPLICA" : "DISABLE ON SLAVE");
            break;
        }
    }
    if ((creating && !draft.comment.isEmpty()) || (!creating && draft.comment != old.comment))
        changes << "COMMENT " + (usesGaussEvents(kind) ? pgEventLiteral(draft.comment) : literal(draft.comment, before.sqlMode));
    if (creating || body != old.body.trimmed()) {
        if (kind == DatabaseKind::OceanBase) {
            const auto bytes = body.toUtf8().toStdString();
            const auto statements = sql::splitStatements(bytes, sql::Dialect::MySQL);
            if (statements.size() != 1 || statements.front().compound)
                fail("OceanBase 事件内容只接受一条 SQL。");
        }
        changes << "DO\n" + body;
    }
    if (changes.isEmpty())
        return {};
    if (!creating && kind == DatabaseKind::PolarDbXStandard)
        fail("PolarDB-X 标准版的服务策略限制 ALTER EVENT。");

    const auto header = creating ? QString("CREATE EVENT ") :
        (kind == DatabaseKind::OceanBase || kind == DatabaseKind::Dolt || usesGaussEvents(kind) || gbase)
            ? QString("ALTER EVENT ") :
        "ALTER DEFINER = " + definerSql(before.definer, kind) + " EVENT ";
    const auto scope = usesGaussEvents(kind) ? before.schema : before.database;
    if (scope.isEmpty())
        fail("请先选择事件所在的 Schema。");
    const auto &name = creating ? draft.name : old.name;
    const auto target = kind == DatabaseKind::OceanBase || kind == DatabaseKind::Dolt
        ? quoteIdentifier(name, kind) : qualified(scope, name, kind);
    auto statement = header + target + '\n' + changes.join('\n');
    if (!statement.endsWith(';'))
        statement += (creating || body != old.body.trimmed()) ? "\n;" : ";";
    return statement;
}

MysqlEventDefinition readMysqlEvent(Database &db, const ConnectionProfile &profile, const QString &name,
                                    const Cancellation &cancel, const QString &schema) {
    checkDriver(profile.driver);
    if (usesGaussEvents(profile.driver))
        return readGaussEvent(db, profile, name, schema, cancel);
    MysqlEventDefinition definition;
    definition.database = profile.database;
    if (definition.database.isEmpty())
        fail("请先选择事件所属的数据库。");
    // DISABLE ON SLAVE is also understood by MySQL 8.0. New MySQL versions use REPLICA.
    auto serverVersion = db.serverVersion();
    if (profile.driver == DatabaseKind::OceanBase && !supportsMysqlEventServer(profile.driver, serverVersion)) {
        serverVersion = checked(db, "SELECT OB_VERSION()", cancel).rows.value(0).value(0).toString();
        if (!supportsMysqlEventServer(profile.driver, serverVersion))
            fail("OceanBase MySQL 模式需要支持 EVENT 的 4.6.3 或以上版本。");
    }
    const auto version = QVersionNumber::fromString(serverVersion);
    definition.replicaKeyword = (usesStandardMySqlDialect(profile.driver) || profile.driver == DatabaseKind::PolarDbMySql ||
        profile.driver == DatabaseKind::GreatSql) &&
        version >= QVersionNumber(8, 2);
    const bool gbase = profile.driver == DatabaseKind::GBase8a;
    if (gbase) {
        const auto active = checked(db, "SELECT DATABASE()", cancel).rows.value(0).value(0).toString();
        if (active != profile.database)
            fail("GBase 8a 当前数据库与事件目标不一致。");
    }
    if (name.isEmpty()) {
        const auto session = checked(db, "SELECT @@session.time_zone, @@session.sql_mode", cancel);
        if (session.rows.isEmpty())
            fail("服务器未返回会话时区和 SQL 模式。");
        definition.timeZone = session.rows.front().value(0).toString();
        definition.sqlMode = session.rows.front().value(1).toString();
        return definition;
    }

    if (gbase) {
        // SHOW EVENTS stays in the active database and virtual cluster.
        // INFORMATION_SCHEMA can expose the same database name in more than one VC.
        const auto listed = checked(db, "SHOW EVENTS", cancel, {}, 8192);
        qsizetype nameIndex = -1;
        for (qsizetype i = 0; i < listed.columns.size(); ++i)
            if (listed.columns[i].compare("Name", Qt::CaseInsensitive) == 0 ||
                listed.columns[i].compare("EVENT_NAME", Qt::CaseInsensitive) == 0)
                nameIndex = i;
        bool found = false;
        for (const auto &row : listed.rows)
            found |= nameIndex >= 0 && row.value(nameIndex).toString() == name;
        if (!found)
            fail("当前虚拟集群未返回该事件。");
    }
    const QString fields =
        "SELECT EVENT_NAME, EVENT_DEFINITION, EVENT_COMMENT, EVENT_TYPE, CAST(EXECUTE_AT AS CHAR), "
        "INTERVAL_VALUE, INTERVAL_FIELD, CAST(STARTS AS CHAR), CAST(ENDS AS CHAR), ON_COMPLETION, STATUS, "
        "TIME_ZONE, SQL_MODE, DEFINER FROM information_schema.EVENTS WHERE EVENT_SCHEMA = ";
    QueryResult result;
    if (gbase) {
        const auto cluster = gbaseSessionVirtualCluster(db, cancel);
        auto query = fields + "? AND EVENT_NAME = ?";
        QVector<QVariant> args{profile.database, name};
        if (!cluster.isEmpty()) {
            query += " AND EVENT_VC = ?";
            args << cluster;
        }
        result = checked(db, query, cancel, args);
    } else {
        result = checked(db, fields + hexText(profile.database) + " AND EVENT_NAME = " + hexText(name), cancel);
    }
    if (result.rows.size() != 1 || result.rows.front().size() != 14)
        fail("找不到事件，或当前账号无法读取事件定义。");
    const auto &row = result.rows.front();
    auto &draft = definition.draft;
    draft.name = row[0].toString();
    draft.body = row[1].toString();
    draft.comment = row[2].toString();
    if (draft.body.trimmed().isEmpty())
        fail("服务器未返回事件内容，请检查当前账号的 EVENT 权限。");
    const auto type = row[3].toString();
    if (type != "ONE TIME" && type != "RECURRING")
        fail("服务器返回了未知的事件计划类型。");
    if (type == "ONE TIME") {
        draft.schedule = MysqlEventSchedule::Once;
        draft.executeAt = row[4].toString();
        if (gbase && draft.executeAt.isEmpty()) draft.executeAt = row[7].toString();
    } else {
        draft.interval = row[5].toString();
        draft.unit = row[6].toString();
        draft.starts = row[7].toString();
        draft.ends = row[8].toString();
    }
    draft.preserve = row[9].toString() == "PRESERVE";
    const auto status = row[10].toString();
    if (status == "ENABLED")
        draft.status = MysqlEventStatus::Enabled;
    else if (status == "DISABLED")
        draft.status = MysqlEventStatus::Disabled;
    else if (status == "SLAVESIDE_DISABLED" || status == "REPLICA_SIDE_DISABLED")
        draft.status = MysqlEventStatus::ReplicaDisabled;
    else
        fail("服务器返回了未知的事件状态。");
    definition.timeZone = row[11].toString();
    definition.sqlMode = row[12].toString();
    definition.definer = row[13].toString();
    return definition;
}

namespace {
QStringList gbaseEventSessionSql(const MysqlEventDefinition &event) {
    static const QRegularExpression timeZonePattern(R"(^[A-Za-z0-9_+:/ -]{1,128}$)");
    static const QRegularExpression sqlModePattern(R"(^[A-Za-z0-9_, ]{0,1024}$)");
    if (!timeZonePattern.match(event.timeZone).hasMatch() || !sqlModePattern.match(event.sqlMode).hasMatch())
        fail("GBase 8a 返回的事件时区或 SQL 模式无法应用。");
    return {"SET SESSION time_zone = " + literal(event.timeZone, {}),
            "SET SESSION sql_mode = " + literal(event.sqlMode, {})};
}
}

QStringList gbaseEventRestoreSql(const MysqlEventDefinition &event) {
    auto create = event;
    create.draft.name.clear();
    auto draft = event.draft;
    draft.status = MysqlEventStatus::Disabled;
    auto sql = mysqlEventSql(DatabaseKind::GBase8a, create, draft);
    sql.insert(7, "DEFINER = " + definerSql(event.definer, DatabaseKind::GBase8a) + ' ');
    return gbaseEventSessionSql(event) << sql;
}

void saveMysqlEvent(Database &db, const ConnectionProfile &profile, const MysqlEventDefinition &before,
                    const MysqlEventDraft &draft, const Cancellation &cancel) {
    if (profile.readOnly || profile.database != before.database)
        fail("当前连接不允许修改该数据库的事件。");
    const auto statement = mysqlEventSql(profile.driver, before, draft);
    if (statement.isEmpty())
        return;
    if (!before.draft.name.isEmpty()) {
        const auto latest = readMysqlEvent(db, profile, before.draft.name, cancel, before.schema);
        if (definitionFields(latest) != definitionFields(before))
            fail("事件已在服务器上修改，请重新打开事件后再保存。");
        if (profile.driver == DatabaseKind::OceanBase || profile.driver == DatabaseKind::Dolt ||
            profile.driver == DatabaseKind::GBase8a || usesGaussEvents(profile.driver)) {
            const auto ownerSql = usesGaussEvents(profile.driver) ? "SELECT CURRENT_USER" : "SELECT CURRENT_USER()";
            const auto owner = checked(db, ownerSql, cancel).rows.value(0).value(0).toString();
            if (owner != latest.definer)
                fail("请使用事件的原定义者账号修改事件。");
        }
    } else if (profile.driver == DatabaseKind::OceanBase || usesGaussEvents(profile.driver) ||
               profile.driver == DatabaseKind::GBase8a) {
        readMysqlEvent(db, profile, {}, cancel, before.schema);
    }
    if (usesGaussEvents(profile.driver)) {
        if (!before.timeZone.isEmpty())
            checked(db, "SELECT pg_catalog.set_config('TimeZone', " + pgEventLiteral(before.timeZone) + ", false)", cancel);
        checked(db, statement, cancel);
        return;
    }
    if (profile.driver == DatabaseKind::Dolt) {
        prepareDoltWrite(db,before.database,cancel);
        if (draft.status == MysqlEventStatus::Enabled &&
            doltWorkingBranch(db,before.database,cancel).section('/',1) != "main")
            fail("当前 Dolt 调度器只在 main 分支执行事件。其他分支可保存停用事件。");
    }
    // A dedicated connection preserves the event's original interpretation
    // of dates and SQL, including when the active query uses a different zone.
    if (profile.driver == DatabaseKind::GBase8a) {
        for (const auto &setting : gbaseEventSessionSql(before))
            checked(db, setting, cancel);
        checked(db, statement, cancel);
        return;
    }
    checked(db, "SET SESSION time_zone = " + hexText(before.timeZone), cancel);
    checked(db, "SET SESSION sql_mode = " + hexText(before.sqlMode), cancel);
    checked(db, statement, cancel);
}

} // namespace navidog
