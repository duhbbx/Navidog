#pragma once

#include "navidog/scheduled_jobs.hpp"

namespace navidog::scheduler {

bool hasVendorAdapter(DatabaseKind);
QStringList vendorJobStatements(DatabaseKind, const ScheduledJobRequest &);
ScheduledJobResult readVendorJobs(Database &, DatabaseKind, const ScheduledJob &, const Cancellation &);
void applyVendorJob(Database &, DatabaseKind, const ScheduledJobRequest &, const Cancellation &);

}
