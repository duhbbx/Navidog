#include "navidog/mysql_event_design.hpp"
#include "navidog/sql/compiler/compiler.hpp"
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
    if (kind != DatabaseKind::MySQL && kind != DatabaseKind::MariaDB)
        fail("事件设计器支持 MySQL 和 MariaDB。");
}

QString literal(QString value, const QString &sqlMode) {
    if (!sqlMode.split(',').contains("NO_BACKSLASH_ESCAPES", Qt::CaseInsensitive))
        value.replace("\\", "\\\\");
    value.replace("'", "''");
    return "'" + value + "'";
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

QString scheduleSql(const MysqlEventDraft &draft) {
    if (draft.schedule == MysqlEventSchedule::Once)
        return "ON SCHEDULE AT " + eventTime(draft.executeAt, "执行时间", true);

    if (!mysqlEventUnits().contains(draft.unit))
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

    auto sql = "ON SCHEDULE EVERY " + (compound ? "'" + interval + "'" : interval) + ' ' + draft.unit;
    if (!starts.isEmpty())
        sql += "\n  STARTS " + starts;
    if (!ends.isEmpty())
        sql += "\n  ENDS " + ends;
    return sql;
}

QueryResult checked(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel->load())
        fail("操作已停止。");
    QueryLimits limits;
    limits.maxRows = 2;
    limits.maxBytes = limits.maxCellBytes = 1024 * 1024;
    limits.rejectInvalidTextEncoding = true;
    auto result = db.executeDefinition(sql, limits, cancel);
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.cancelled)
        fail("操作已停止。");
    if (result.truncated || result.cellTruncated)
        fail("事件定义超过可编辑大小。");
    return result;
}

} // namespace

QStringList mysqlEventUnits() {
    using sql::compiler::IntervalUnit;
    QStringList units;
    for (int i = int(IntervalUnit::Year); i <= int(IntervalUnit::MinuteSecond); ++i) {
        const auto unit = static_cast<IntervalUnit>(i);
        if (unit != IntervalUnit::Microsecond)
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
    if (draft.comment.toUcs4().size() > 64 || draft.comment.contains(QChar::Null))
        fail("事件注释最多可输入 64 个字符。");

    QStringList changes;
    if (creating || scheduleFields(draft) != scheduleFields(old))
        changes << scheduleSql(draft);
    if (creating || draft.preserve != old.preserve)
        changes << (draft.preserve ? "ON COMPLETION PRESERVE" : "ON COMPLETION NOT PRESERVE");
    if (!creating && draft.name != old.name)
        changes << "RENAME TO " + qualified(before.database, draft.name, kind);
    if (creating || draft.status != old.status) {
        switch (draft.status) {
        case MysqlEventStatus::Enabled: changes << "ENABLE"; break;
        case MysqlEventStatus::Disabled: changes << "DISABLE"; break;
        case MysqlEventStatus::ReplicaDisabled:
            changes << (before.replicaKeyword ? "DISABLE ON REPLICA" : "DISABLE ON SLAVE");
            break;
        }
    }
    if ((creating && !draft.comment.isEmpty()) || (!creating && draft.comment != old.comment))
        changes << "COMMENT " + literal(draft.comment, before.sqlMode);
    if (creating || body != old.body.trimmed())
        changes << "DO\n" + body;
    if (changes.isEmpty())
        return {};

    const auto header = creating ? "CREATE EVENT " : "ALTER DEFINER = " + definerSql(before.definer, kind) + " EVENT ";
    auto statement = header + qualified(before.database, creating ? draft.name : old.name, kind) +
                     '\n' + changes.join('\n');
    if (!statement.endsWith(';'))
        statement += (creating || body != old.body.trimmed()) ? "\n;" : ";";
    return statement;
}

MysqlEventDefinition readMysqlEvent(Database &db, const ConnectionProfile &profile, const QString &name,
                                    const Cancellation &cancel) {
    checkDriver(profile.driver);
    MysqlEventDefinition definition;
    definition.database = profile.database;
    if (definition.database.isEmpty())
        fail("请先选择事件所属的数据库。");
    // DISABLE ON SLAVE is also understood by MySQL 8.0. New MySQL versions use REPLICA.
    const auto version = QVersionNumber::fromString(db.serverVersion());
    definition.replicaKeyword = profile.driver == DatabaseKind::MySQL && version >= QVersionNumber(8, 2);
    if (name.isEmpty()) {
        const auto session = checked(db, "SELECT @@session.time_zone, @@session.sql_mode", cancel);
        if (session.rows.isEmpty())
            fail("服务器未返回会话时区和 SQL 模式。");
        definition.timeZone = session.rows.front().value(0).toString();
        definition.sqlMode = session.rows.front().value(1).toString();
        return definition;
    }

    const auto result = checked(db,
        "SELECT EVENT_NAME, EVENT_DEFINITION, EVENT_COMMENT, EVENT_TYPE, CAST(EXECUTE_AT AS CHAR), "
        "INTERVAL_VALUE, INTERVAL_FIELD, CAST(STARTS AS CHAR), CAST(ENDS AS CHAR), ON_COMPLETION, STATUS, "
        "TIME_ZONE, SQL_MODE, DEFINER FROM information_schema.EVENTS WHERE EVENT_SCHEMA = " +
        hexText(profile.database) + " AND EVENT_NAME = " + hexText(name), cancel);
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

void saveMysqlEvent(Database &db, const ConnectionProfile &profile, const MysqlEventDefinition &before,
                    const MysqlEventDraft &draft, const Cancellation &cancel) {
    if (profile.readOnly || profile.database != before.database)
        fail("当前连接不允许修改该数据库的事件。");
    const auto statement = mysqlEventSql(profile.driver, before, draft);
    if (statement.isEmpty())
        return;
    if (!before.draft.name.isEmpty()) {
        const auto latest = readMysqlEvent(db, profile, before.draft.name, cancel);
        if (definitionFields(latest) != definitionFields(before))
            fail("事件已在服务器上修改，请重新打开事件后再保存。");
    }
    // A dedicated connection preserves the event's original interpretation
    // of dates and SQL, including when the active query uses a different zone.
    checked(db, "SET SESSION time_zone = " + hexText(before.timeZone), cancel);
    checked(db, "SET SESSION sql_mode = " + hexText(before.sqlMode), cancel);
    checked(db, statement, cancel);
}

} // namespace navidog
