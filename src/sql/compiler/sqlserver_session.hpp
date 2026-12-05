#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <array>

namespace navidog::sql::compiler {
struct SqlServerSetSpelling {
  SqlServerSetOption option;
  std::string_view name;
  bool statistics = false;
  bool babelfish = false;
};
inline constexpr std::array sqlServerSetSpellings{
    SqlServerSetSpelling{SqlServerSetOption::AnsiDefaults, "ANSI_DEFAULTS"},
    SqlServerSetSpelling{SqlServerSetOption::AnsiNullDfltOff, "ANSI_NULL_DFLT_OFF"},
    SqlServerSetSpelling{SqlServerSetOption::AnsiNullDfltOn, "ANSI_NULL_DFLT_ON"},
    SqlServerSetSpelling{SqlServerSetOption::AnsiNulls, "ANSI_NULLS"},
    SqlServerSetSpelling{SqlServerSetOption::AnsiPadding, "ANSI_PADDING"},
    SqlServerSetSpelling{SqlServerSetOption::AnsiWarnings, "ANSI_WARNINGS"},
    SqlServerSetSpelling{SqlServerSetOption::ArithAbort, "ARITHABORT"},
    SqlServerSetSpelling{SqlServerSetOption::ArithIgnore, "ARITHIGNORE"},
    SqlServerSetSpelling{SqlServerSetOption::ConcatNullYieldsNull, "CONCAT_NULL_YIELDS_NULL"},
    SqlServerSetSpelling{SqlServerSetOption::CursorCloseOnCommit, "CURSOR_CLOSE_ON_COMMIT"},
    SqlServerSetSpelling{SqlServerSetOption::FmtOnly, "FMTONLY"},
    SqlServerSetSpelling{SqlServerSetOption::ForcePlan, "FORCEPLAN"},
    SqlServerSetSpelling{SqlServerSetOption::ImplicitTransactions, "IMPLICIT_TRANSACTIONS"},
    SqlServerSetSpelling{SqlServerSetOption::NoCount, "NOCOUNT"},
    SqlServerSetSpelling{SqlServerSetOption::NumericRoundAbort, "NUMERIC_ROUNDABORT"},
    SqlServerSetSpelling{SqlServerSetOption::QuotedIdentifier, "QUOTED_IDENTIFIER"},
    SqlServerSetSpelling{SqlServerSetOption::RemoteProcTransactions, "REMOTE_PROC_TRANSACTIONS"},
    SqlServerSetSpelling{SqlServerSetOption::XactAbort, "XACT_ABORT"},
    SqlServerSetSpelling{SqlServerSetOption::StatisticsIo, "IO", true},
    SqlServerSetSpelling{SqlServerSetOption::StatisticsProfile, "PROFILE", true},
    SqlServerSetSpelling{SqlServerSetOption::StatisticsTime, "TIME", true},
    SqlServerSetSpelling{SqlServerSetOption::StatisticsXml, "XML", true},
    SqlServerSetSpelling{SqlServerSetOption::BabelfishShowplanAll, "BABELFISH_SHOWPLAN_ALL", false, true},
    SqlServerSetSpelling{SqlServerSetOption::BabelfishStatisticsProfile, "BABELFISH_STATISTICS PROFILE", false, true},
};
const SqlServerSetSpelling *sqlServerSetSpelling(SqlServerSetOption);
const SqlServerSetSpelling *sqlServerSetSpelling(std::string_view word, bool statistics);
std::optional<bool> sqlServerSessionChange(const SqlServerSet &, SqlServerSetOption);
} // namespace navidog::sql::compiler
