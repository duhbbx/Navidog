#pragma once

#include "quesail/scheduled_jobs.hpp"

namespace quesail::scheduler {

bool hasVendorAdapter(DatabaseKind);
QStringList vendorJobStatements(DatabaseKind, const ScheduledJobRequest &);
ScheduledJobResult readVendorJobs(Database &, DatabaseKind, const ScheduledJob &, const Cancellation &);
void applyVendorJob(Database &, DatabaseKind, const ScheduledJobRequest &, const Cancellation &);

}
