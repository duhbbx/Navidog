#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
std::string_view mySqlReplicationOptionSpelling(const MySqlReplicationOption &);
std::string_view mySqlReplicationHead(const MySqlReplication &);
std::string_view mySqlReplicationResetSpelling(const MySqlReplication::Reset &);
bool mySqlReplicationOptionSecret(const MySqlReplicationOption &);
void selectMySqlReplicationTerminology(MySqlReplication &, const LanguageOptions &target);
} // namespace quesail::sql::compiler
