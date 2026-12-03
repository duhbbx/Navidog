#pragma once

#include "database.hpp"

namespace navidog {

enum class ScheduledJobAction { List, Read, Save, Enable, Disable, Remove };

struct ScheduledJob {
    QString key, name, owner, database, state, nextRun;
    QString body, schedule, startAt, endAt, comment;
    QString program, programSchema, revision, stepName, scheduleName;
    bool enabled = false, preserve = true, editable = true;
    int intervalDays = 1, stepId = 0, scheduleId = 0;
    int maxInvocations = -1;
    bool once = false;
};

struct ScheduledJobRequest {
    ScheduledJobAction action = ScheduledJobAction::List;
    ScheduledJob selected;
    ScheduledJob draft;
};

struct ScheduledJobResult {
    QVector<ScheduledJob> jobs;
    QString error;
    bool truncated = false, cancelled = false;
};

bool supportsPgCron(DatabaseKind);
bool supportsScheduledJobs(DatabaseKind);
bool supportsScheduledJobToggle(DatabaseKind);
bool usesOracleScheduler(DatabaseKind);
QString scheduledJobsName(DatabaseKind);
QString scheduledJobSql(DatabaseKind, const ScheduledJobRequest &);
ScheduledJobResult runScheduledJobRequest(Database &, const ConnectionProfile &,
                                          const ScheduledJobRequest &, const Cancellation &);

} // namespace navidog

Q_DECLARE_METATYPE(navidog::ScheduledJobResult)
