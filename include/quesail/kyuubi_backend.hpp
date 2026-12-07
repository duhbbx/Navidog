#pragma once

#include "database.hpp"

namespace quesail {

// Empty means the JDBC URL defers backend selection to the Kyuubi server.
QString configuredKyuubiEngine(const ConnectionProfile&);
bool canUseSparkObjectDialect(const ConnectionProfile&);
bool kyuubiSparkSession(Database&,const ConnectionProfile&,const Cancellation&);

}
