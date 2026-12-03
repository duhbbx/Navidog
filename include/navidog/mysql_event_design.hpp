#pragma once
#include "catalog.hpp"

namespace navidog {

enum class MysqlEventSchedule { Once, Recurring };
enum class MysqlEventStatus { Enabled, Disabled, ReplicaDisabled };

struct MysqlEventDraft {
    QString name, body, comment;
    MysqlEventSchedule schedule = MysqlEventSchedule::Recurring;
    QString interval = "1", unit = "DAY";
    QString executeAt, starts, ends;
    bool preserve = true;
    MysqlEventStatus status = MysqlEventStatus::Disabled;
};

struct MysqlEventDefinition {
    MysqlEventDraft draft;
    QString database, timeZone, sqlMode, definer;
    bool replicaKeyword = false;
};

struct MysqlEventResult {
    MysqlEventDefinition definition;
    QString error;
    bool cancelled = false;
};

QStringList mysqlEventUnits();
QString mysqlEventSql(DatabaseKind, const MysqlEventDefinition &, const MysqlEventDraft &);
MysqlEventDefinition readMysqlEvent(Database &, const ConnectionProfile &, const QString &name, const Cancellation &);
void saveMysqlEvent(Database &, const ConnectionProfile &, const MysqlEventDefinition &, const MysqlEventDraft &,
                    const Cancellation &);

} // namespace navidog

Q_DECLARE_METATYPE(navidog::MysqlEventResult)
