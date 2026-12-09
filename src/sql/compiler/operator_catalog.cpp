#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "firebird_numeric.hpp"
#include "parser.hpp"
#include <limits>
#include <stdexcept>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
using DialectMask = std::uint64_t;
static_assert(static_cast<unsigned>(Dialect::Count) <= std::numeric_limits<DialectMask>::digits);
constexpr DialectMask mask(Dialect d) {
  const auto index = static_cast<unsigned>(d);
  return index < std::numeric_limits<DialectMask>::digits ? DialectMask{1} << index : 0;
}
constexpr DialectMask PG=mask(Dialect::PostgreSQL), ORA=mask(Dialect::Oracle),
 SS=mask(Dialect::SQLServer), SQ=mask(Dialect::SQLite),
 TI=mask(Dialect::TiDB), OB=mask(Dialect::OceanBase),
 H2=mask(Dialect::H2), DB2=mask(Dialect::Db2), FB=mask(Dialect::Firebird), TR=mask(Dialect::Trino),
 SP=mask(Dialect::SparkSql), CB=mask(Dialect::CouchbaseSql),
 WH=mask(Dialect::SparkSql)|mask(Dialect::GoogleSql)|mask(Dialect::Snowflake)|
    mask(Dialect::Impala)|mask(Dialect::Dremio)|mask(Dialect::Databend),
 KY=mask(Dialect::Kylin), HA=mask(Dialect::SapHana), PH=mask(Dialect::Phoenix),
 IFX=mask(Dialect::Informix), VE=mask(Dialect::Vertica), TD=mask(Dialect::Teradata), EX=mask(Dialect::Exasol),
 QU=mask(Dialect::QuestDb), INF=mask(Dialect::InfluxDb3), CN=mask(Dialect::CnosDb),
 TSDB=mask(Dialect::Tdengine), IOT=mask(Dialect::IoTDbTable)|mask(Dialect::IoTDbTree),
 IG=mask(Dialect::Ignite2)|mask(Dialect::Ignite3),
 AC=mask(Dialect::Access), IS=mask(Dialect::Iris)|mask(Dialect::Cache),
 EJ=mask(Dialect::HsqlDb)|mask(Dialect::Derby), CU=mask(Dialect::Cubrid), SA=mask(Dialect::SqlAnywhere), KS=mask(Dialect::KsqlDb), NZ=mask(Dialect::Netezza), VT=mask(Dialect::VoltDb),
 MY=mask(Dialect::MySQL)|mask(Dialect::MariaDB)|OB|TI, ALL=PG|ORA|SS|SQ|MY|H2|WH|KY|HA|PH|IFX|VE|TD|EX|QU|INF|CN|TSDB|IOT|IG|AC|IS|EJ;
constexpr auto many=std::numeric_limits<std::size_t>::max();
std::shared_ptr<const SqlType> nativeType(TypeFamily family, std::string opaque = {}) {
  SqlType type;
  type.family = family;
  if (!opaque.empty()) type.opaqueName.push_back(std::move(opaque));
  return std::make_shared<const SqlType>(std::move(type));
}
const std::shared_ptr<const SqlType> &nativeBigint() {
  static const auto type = [] {
    SqlType integer;
    integer.family = TypeFamily::Integer;
    integer.bits = 64;
    integer.unsignedInteger = false;
    return std::make_shared<const SqlType>(std::move(integer));
  }();
  return type;
}
const TableDefinition *yugabyteServersResult(const LanguageOptions &options) {
  static const auto legacy = [] {
    const auto text = nativeType(TypeFamily::String);
    const auto &integer = nativeBigint();
    TableDefinition result;
    result.columns = {{"host", ValueType::String, text}, {"port", ValueType::Integer, integer},
                      {"num_connections", ValueType::Integer, integer}, {"node_type", ValueType::String, text},
                      {"cloud", ValueType::String, text}, {"region", ValueType::String, text},
                      {"zone", ValueType::String, text}, {"public_ip", ValueType::String, text},
                      {"uuid", ValueType::String, text}};
    return result;
  }();
  static const auto current = [] {
    auto result = legacy;
    result.columns.push_back({"universe_uuid", ValueType::String, legacy.columns.front().sqlType});
    return result;
  }();
  static const auto partial = [] {
    auto result = legacy;
    result.complete = result.arityKnown = false;
    return result;
  }();
  const auto &release = options.nativeProductVersion;
  if (!release || !release->minor) return &partial;
  if (release->major == 2) {
    if (*release->minor < 20 || (*release->minor == 25 && !release->patch)) return &partial;
    return release->couldMeet(2, 25, 2) ? &current : &legacy;
  }
  return release->couldMeet(2025, 1) ? &current : &legacy;
}
const TableDefinition *yugabyteTablePropertiesResult(const LanguageOptions &) {
  static const auto shape = [] {
    const auto oid = nativeType(TypeFamily::Unknown, "oid");
    const auto boolean = nativeType(TypeFamily::Boolean);
    const auto &integer = nativeBigint();
    TableDefinition result;
    result.columns = {{"num_tablets", ValueType::Integer, integer},
                      {"num_hash_key_columns", ValueType::Integer, integer},
                      {"is_colocated", ValueType::Boolean, boolean},
                      {"tablegroup_oid", ValueType::Unknown, oid},
                      {"colocation_id", ValueType::Unknown, oid}};
    return result;
  }();
  return &shape;
}
struct Entry { OperatorInfo info; DialectMask dialects; bool nativeQualified; };
using Entries = std::vector<Entry>;
const std::unordered_map<std::string, Entries> &registry() {
  static const auto entries = [] {
    std::unordered_map<std::string, Entries> out;
    const auto insert = [&](OperatorInfo info, DialectMask dialects, bool qualified) {
      auto &variants = out[info.name];
      for (const auto &variant : variants)
        if ((variant.dialects & dialects) && variant.info.nativeProfile == info.nativeProfile)
          throw std::logic_error("overlapping SQL builtin profiles for " + info.name);
      variants.push_back({std::move(info), dialects, qualified});
    };
    const auto add = [&](const char *name, RoutineKind kind, DialectMask dialects,
                         std::size_t lo, std::size_t hi, ValueType type = ValueType::Unknown,
                         bool first = false, bool common = false, bool qualified = true,
                         FunctionVolatility volatility = FunctionVolatility::Immutable) {
      OperatorInfo info;
      info.name = name;
      info.kind = kind;
      info.volatility = volatility;
      info.minArguments = lo;
      info.maxArguments = hi;
      info.fixedResult = type;
      info.resultFromFirst = first;
      info.commonResult = common;
      insert(std::move(info), dialects, qualified);
    };
    const auto agg=RoutineKind::Aggregate, scalar=RoutineKind::Scalar, win=RoutineKind::Window;
    add("GROUPING",scalar,PG|ORA|SS|MY|KY,1,64,ValueType::Integer,false,false,false);
    add("COUNT",agg,(ALL & ~QU)|DB2|FB|TR|CU|SA|KS|NZ|VT|CB,1,1,ValueType::Integer);
    for (const auto *name : {"ROWNUM", "INST_NUM", "GROUPBY_NUM", "ORDERBY_NUM"})
      add(name,scalar,CU,0,0,ValueType::Integer,false,false,false);
    add("COUNT",agg,QU,0,1,ValueType::Integer);
    add("COUNT_BIG",agg,SS|DB2,1,1,ValueType::Integer);
    add("%SQLUPPER",scalar,IS,1,1,ValueType::String,false,false,false);
    add("%EXACT",scalar,IS,1,1,ValueType::String,false,false,false);
    add("TIDB_VERSION",scalar,TI,0,0,ValueType::String,false,false,false);
    add("H2VERSION",scalar,H2,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    add("CURRENT_SCHEMA",scalar,H2|mask(Dialect::MonetDb),0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    add("RANDOM_UUID",scalar,H2,0,1,ValueType::Unknown,false,false,false,FunctionVolatility::Volatile);
    add("TIDB_CURRENT_TSO",scalar,TI,0,0,ValueType::Integer,false,false,false,FunctionVolatility::Volatile);
    add("OB_VERSION",scalar,OB,0,0,ValueType::String,false,false,false);
    for (auto name : {"DATABASE", "SCHEMA"})
      add(name, scalar, MY, 0, 0, ValueType::String, false, false, false, FunctionVolatility::Stable);
    for(auto name:{"SUM","MIN","MAX"})add(name,agg,ALL|DB2|FB|TR|CU|SA|KS|NZ|VT|CB,1,1,ValueType::Unknown,true);
    add("LIST",agg,SA,1,2,ValueType::String);
    add("AVG",agg,ALL|DB2|FB|TR|CU|SA|KS|NZ|VT|CB,1,1,ValueType::Decimal);
    add("TOTAL",agg,SQ,1,1,ValueType::Decimal);
    for(auto name:{"STDDEV","STDDEV_POP","STDDEV_SAMP","VARIANCE","VAR_POP","VAR_SAMP"})
      add(name,agg,PG|ORA|MY,1,1,ValueType::Decimal);
    add("STD",agg,MY,1,1,ValueType::Decimal);
    for(auto name:{"BIT_AND","BIT_OR","BIT_XOR"})
      add(name,agg,MY,1,1);
    add("JSON_ARRAYAGG",agg,MY|SS,1,1);
    add("JSON_OBJECTAGG",agg,MY|SS,2,2);
    add("STRING_AGG",agg,PG|SS,2,2,ValueType::String);
    add("GROUP_CONCAT",agg,MY|SQ,1,many,ValueType::String);
    add("LISTAGG",agg,ORA,1,2,ValueType::String);
    add("LIST",agg,FB,1,2);
    add("NOW",scalar,VT,0,0,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    for (const auto *name : {"EARLIEST_BY_OFFSET", "LATEST_BY_OFFSET"})
      add(name, agg, KS, 1, 3);
    for (const auto *name : {"COLLECT_LIST", "COLLECT_SET"})
      add(name, agg, KS | SP, 1, 1);
    add("MAP", scalar, SP, 0, many);
    add("NAMED_STRUCT", scalar, SP, 0, many);
    add("COUNT_DISTINCT", agg, KS, 1, 1, ValueType::Integer);
    add("GEN_ID",scalar,FB,2,2,ValueType::Integer,false,false,false,FunctionVolatility::Volatile);
    add("RDB$GET_CONTEXT",scalar,FB,2,2,ValueType::String,false,false,false,FunctionVolatility::Stable);
    add("IIF",scalar,FB,3,3);
    for (auto name : {"ARRAY_AGG", "JSON_AGG", "JSONB_AGG", "XMLAGG"})
      add(name, agg, PG, 1, 1);
    add("ARRAY_AGG", agg, CB, 1, 1);
    add("ARRAY_LENGTH", scalar, CB, 1, 1, ValueType::Integer, false, false, false);
    add("META", scalar, CB, 0, 1, ValueType::Unknown, false, false, false, FunctionVolatility::Stable);
    add("UUID", scalar, CB, 0, 0, ValueType::String, false, false, false, FunctionVolatility::Volatile);
    add("RANDOM", scalar, CB, 0, 1, ValueType::Decimal, false, false, false, FunctionVolatility::Volatile);
    for (const auto *name : {"NOW_MILLIS", "NOW_STR", "NOW_UTC"})
      add(name, scalar, CB, 0, 1, ValueType::Unknown, false, false, false, FunctionVolatility::Stable);
    for (const auto *name : {"CLOCK_MILLIS", "CLOCK_STR", "CLOCK_UTC"})
      add(name, scalar, CB, 0, 1, ValueType::Unknown, false, false, false, FunctionVolatility::Volatile);
    for (auto name : {"JSON_OBJECT_AGG", "JSONB_OBJECT_AGG"})
      add(name, agg, PG, 2, 2);
    add("MODE",agg,PG,1,1,ValueType::Unknown,true);
    for (auto name:{"PERCENTILE_DISC","PERCENTILE_CONT"})
      add(name,agg,PG|SS,2,2);
    for (auto name:{"MODE","PERCENTILE_DISC","PERCENTILE_CONT"})
      out.at(name).front().info.requiresWithinGroup=true;
    for (auto name : {"APPROX_PERCENTILE_CONT", "APPROX_PERCENTILE_DISC"}) {
      add(name, agg, SS, 2, 2, ValueType::Unknown, false, false, false, FunctionVolatility::Volatile);
      out.at(name).front().info.requiresWithinGroup = true;
    }
    add("UNNEST",RoutineKind::TableFunction,PG,1,1,ValueType::Unknown);
    add("ARRAY_TO_STRING", scalar, PG, 2, 3, ValueType::String);
    add("PG_LISTENING_CHANNELS", RoutineKind::TableFunction, PG, 0, 0, ValueType::String,
        false, false, true, FunctionVolatility::Stable);
    add("PG_NOTIFY", scalar, PG, 2, 2, ValueType::Unknown,
        false, false, true, FunctionVolatility::Volatile);
    add("PG_NOTIFICATION_QUEUE_USAGE", scalar, PG, 0, 0, ValueType::Unknown,
        false, false, true, FunctionVolatility::Volatile);
    for (const auto *name : {"SUPPRESS_REDUNDANT_UPDATES_TRIGGER", "TSVECTOR_UPDATE_TRIGGER",
                             "TSVECTOR_UPDATE_TRIGGER_COLUMN"})
      add(name, RoutineKind::TriggerFunction, PG, 0, 0, ValueType::Unknown, false, false, true,
          FunctionVolatility::Volatile);
    add("ROW_TO_JSON",scalar,PG,1,2);
    add("GENERATE_SERIES",RoutineKind::TableFunction,PG,2,4,ValueType::Unknown,
        false,false,true,FunctionVolatility::Stable);
    for(auto name:{"BOOL_AND","BOOL_OR"})add(name,agg,PG,1,1,ValueType::Boolean);
    add("ARRAY_AGG",agg,TR,1,1);
    add("MAP",scalar,TR,0,2);
    add("CARDINALITY",scalar,TR,1,1,ValueType::Integer);
    add("ELEMENT_AT",scalar,TR,2,2);
    add("COUNT_IF",agg,TR,1,1,ValueType::Integer);
    add("APPROX_DISTINCT",agg,TR,1,2,ValueType::Integer);
    add("DATE_ADD",scalar,TR,3,3);
    add("DATE_DIFF",scalar,TR,3,3,ValueType::Integer);
    add("LENGTH",scalar,TR,1,1,ValueType::Integer);
    for(auto name:{"ROW_NUMBER","RANK","DENSE_RANK"})add(name,win,ALL|DB2|FB|TR,0,0,ValueType::Integer);
    for(auto name:{"PERCENT_RANK","CUME_DIST"})add(name,win,ALL|FB|TR,0,0,ValueType::Decimal);
    add("NTILE",win,ALL|FB|TR,1,1,ValueType::Integer);
    for(auto name:{"LAG","LEAD"})add(name,win,ALL|FB|TR,1,3,ValueType::Unknown,true);
    for(auto name:{"FIRST_VALUE","LAST_VALUE"})add(name,win,ALL|FB|TR,1,1,ValueType::Unknown,true);
    add("NTH_VALUE",win,PG|ORA|MY|SQ|FB|TR,2,2,ValueType::Unknown,true);
    add("ABS",scalar,ALL|DB2|FB|TR,1,1,ValueType::Unknown,true);
    add("ROUND",scalar,ALL|FB,1,3,ValueType::Unknown,true);
    add("COALESCE",scalar,ALL|DB2|FB|TR,1,many,ValueType::Unknown,false,true,false);
    add("NULLIF",scalar,ALL|DB2|FB|TR,2,2,ValueType::Unknown,true,false,false);
    for(auto name:{"LOWER","UPPER"})add(name,scalar,ALL|DB2|FB|TR,1,1,ValueType::String);
    for(auto name:{"TRIM","LTRIM","RTRIM"})add(name,scalar,ALL,1,2,ValueType::String);
    add("REPLACE",scalar,ALL|FB,3,3,ValueType::String);
    add("INSERT",scalar,MY,4,4,ValueType::String);
    for(auto name:{"CONCAT","CONCAT_WS"})add(name,scalar,PG|MY|SS,1,many,ValueType::String);
    add("SUBSTRING",scalar,PG|MY|SS|SQ,2,3,ValueType::String);
    add("LENGTH",scalar,PG|ORA|MY|SQ,1,1,ValueType::Integer);
    add("CHAR_LENGTH",scalar,PG|MY|FB,1,1,ValueType::Integer);
    add("CHARACTER_LENGTH",scalar,FB,1,1,ValueType::Integer);
    add("BIT_LENGTH",scalar,FB,1,1,ValueType::Integer);
    add("DECODE",scalar,PG,2,2,ValueType::Binary);
    add("OCTET_LENGTH",scalar,PG|MY|SQ|FB,1,1,ValueType::Integer);
    add("LEN",scalar,SS,1,1,ValueType::Integer);
    add("INSTR",scalar,ORA|MY|SQ,2,4,ValueType::Integer);
    add("SUBSTR",scalar,PG|ORA|MY|SQ,2,3,ValueType::String);
    for(auto name:{"LEFT","RIGHT"})add(name,scalar,PG|MY|SS|FB,2,2,ValueType::String);
    add("IFNULL",scalar,MY|SQ,2,2,ValueType::Unknown,false,true);
    add("IF",scalar,MY,3,3,ValueType::Unknown,false,true);
    add("NVL",scalar,H2|ORA|mask(Dialect::MariaDB),2,2,ValueType::Unknown,false,true);
    add("NVL2",scalar,H2|ORA|mask(Dialect::MariaDB),3,3);
    add("DECODE",scalar,ORA|H2,3,many);
    add("HEXTORAW",scalar,H2,1,1,ValueType::String,false,false,true);
    add("RAWTOHEX",scalar,H2,1,1,ValueType::String,false,false,true);
    add("DECODE",scalar,mask(Dialect::MariaDB),2,2,ValueType::Binary);
    add("SYSDATE",scalar,mask(Dialect::MariaDB),0,1,ValueType::Unknown,false,false,false,FunctionVolatility::Volatile);
    add("SYS_CONNECT_BY_PATH",scalar,ORA,2,2,ValueType::String,false,false,false,
        FunctionVolatility::Stable);
    add("ISNULL",scalar,SS,2,2,ValueType::Unknown,true);
    for(auto name:{"TO_CHAR","TO_DATE","TO_NUMBER"})add(name,scalar,PG|ORA,1,3);
    for(auto name:{"GREATEST","LEAST"})add(name,scalar,PG|ORA|MY|H2,1,many,ValueType::Unknown,false,true,false);
    for(auto name:{"DATE_TRUNC","EXTRACT","SPLIT_PART"})add(name,scalar,PG,1,3);
    for(auto name:{"DATE_FORMAT","DATE_ADD","DATE_SUB","ADDDATE","SUBDATE"})add(name,scalar,MY,2,2);
    for (auto name : {"DAY", "DAYOFMONTH", "DAYOFWEEK", "DAYOFYEAR", "HOUR", "MICROSECOND",
                      "MINUTE", "MONTH", "QUARTER", "SECOND", "TO_DAYS", "TO_SECONDS", "WEEKDAY", "YEAR"})
      add(name,scalar,MY,1,1,ValueType::Integer);
    add("DATEDIFF",scalar,MY|KY,2,2,ValueType::Integer);
    add("DAYOFWEEK",scalar,KY,1,1,ValueType::Integer);
    add("DAYS_BETWEEN",scalar,HA,2,2,ValueType::Integer);
    add("TO_NVARCHAR",scalar,HA,1,2,ValueType::String);
    add("REGEXP_SUBSTR",scalar,PH,2,3,ValueType::String);
    add("HASH",scalar,VE,1,many,ValueType::Integer);
    add("DATE_BIN",scalar,INF|CN,2,3);
    add("DATE_BIN_GAPFILL",scalar,INF,2,3);
    add("LOCF",scalar,INF,1,1,ValueType::Unknown,true);
    add("INTERPOLATE",scalar,INF,1,1,ValueType::Unknown,true);
    for (auto name : {"SELECTOR_FIRST", "SELECTOR_LAST", "SELECTOR_MIN", "SELECTOR_MAX"})
      add(name,agg,INF,2,2);
    add("YEARWEEK",scalar,MY,1,2,ValueType::Integer);
    for (auto name : {"CEIL", "CEILING", "FLOOR", "TIME_TO_SEC"}) add(name,scalar,MY,1,1);
    add("MOD",scalar,MY|ORA,2,2);
    add("UNIX_TIMESTAMP",scalar,MY,0,1,ValueType::Unknown,false,false,true,FunctionVolatility::Stable);
    for (const auto name : {"CHARSET", "COLLATION"}) add(name,scalar,MY,1,1,ValueType::String);
    add("COERCIBILITY",scalar,MY,1,1,ValueType::Integer);
    add("JSON_EXTRACT",scalar,MY|SQ,2,many);
    add("JSON_VALUE", scalar, mask(Dialect::MySQL) | mask(Dialect::MariaDB), 2, 2, ValueType::String);
    for (auto name:{"JSON_OBJECT","JSON_ARRAY"})add(name,scalar,SS|MY,0,many,ValueType::String);
    for(auto name:{"ADD_MONTHS","MONTHS_BETWEEN","TRUNC"})add(name,scalar,ORA,1,2);
    for(auto name:{"DATEADD","DATEDIFF","CONVERT","TRY_CONVERT","TRY_CAST"})add(name,scalar,SS,1,4);
    for(auto name:{"ERROR_NUMBER","ERROR_SEVERITY","ERROR_STATE","ERROR_LINE"})
      add(name,scalar,SS,0,0,ValueType::Integer,false,false,false,FunctionVolatility::Stable);
    for(auto name:{"ERROR_MESSAGE","ERROR_PROCEDURE"})
      add(name,scalar,SS,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    for(auto name:{"STRFTIME","JULIANDAY","DATETIME"})add(name,scalar,SQ,1,many);
    for(auto name:{"DATE","TIME"})add(name,scalar,MY,1,1);
    add("TIMESTAMP",scalar,MY,1,2);
    add("NOW",scalar,PG|MY,0,1,ValueType::Unknown,false,false,true,FunctionVolatility::Stable);
    for (const auto *clock : {"CLOCK_TIMESTAMP", "TIMEOFDAY"})
      add(clock, scalar, PG, 0, 0, ValueType::Unknown, false, false, true, FunctionVolatility::Volatile);
    for (const auto *clock : {"STATEMENT_TIMESTAMP", "TRANSACTION_TIMESTAMP"})
      add(clock, scalar, PG, 0, 0, ValueType::Unknown, false, false, true, FunctionVolatility::Stable);
    add("TIDB_BOUNDED_STALENESS",scalar,TI,2,2,ValueType::Unknown,false,false,true,FunctionVolatility::Stable);
    for(auto name:{"CURDATE","UTC_DATE"})
      add(name,scalar,MY,0,0,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    for(auto name:{"CURTIME","UTC_TIME","UTC_TIMESTAMP"})
      add(name,scalar,MY,0,1,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    add("CURRENT_DATE",scalar,ALL,0,0,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    add("CURRENT_USER",scalar,PG|MY|SS|H2,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    for (auto name:{"CURRENT_CATALOG","CURRENT_ROLE","CURRENT_SCHEMA","USER"})
      add(name,scalar,PG,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    add("USER",scalar,mask(Dialect::Derby),0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    for (auto name:{"USER","SESSION_USER","SYSTEM_USER"})
      if (auto found=out.find(name);found!=out.end()) found->second.front().dialects|=SS;
      else add(name,scalar,SS,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    for(auto name:{"CURRENT_TIME","CURRENT_TIMESTAMP","LOCALTIME","LOCALTIMESTAMP"})
      add(name,scalar,std::string_view(name)=="CURRENT_TIMESTAMP"?ALL:ALL&~SS,0,1,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    for(auto name:{"SYSDATE","SYSTIMESTAMP"})add(name,scalar,ORA,0,0,ValueType::Unknown,false,false,false,FunctionVolatility::Stable);
    for (auto name : {"SESSIONTIMEZONE", "DBTIMEZONE"})
      add(name,scalar,ORA,0,0,ValueType::String,false,false,false,FunctionVolatility::Stable);
    add("INTERVAL",scalar,MY,2,many,ValueType::Integer);
    for(auto name:{"GETDATE","GETUTCDATE","SYSDATETIME","SYSUTCDATETIME","SYSDATETIMEOFFSET"})
      add(name,scalar,SS,0,0,ValueType::Unknown,false,false,true,FunctionVolatility::Stable);
    add("RANDOM",scalar,PG|SQ,0,0,ValueType::Unknown,false,false,true,FunctionVolatility::Volatile);
    add("RANDOM_NORMAL",scalar,PG,0,2,ValueType::Unknown,false,false,true,FunctionVolatility::Volatile);
    add("RANDOMBLOB",scalar,SQ,1,1,ValueType::Binary,false,false,true,FunctionVolatility::Volatile);
    add("RAND",scalar,MY|SS,0,1,ValueType::Decimal,false,false,true,FunctionVolatility::Volatile);
    add("UUID",scalar,MY,0,0,ValueType::String,false,false,true,FunctionVolatility::Volatile);
    add("NEWID",scalar,SS,0,0,ValueType::Unknown,false,false,true,FunctionVolatility::Volatile);
    for(auto name:{"NEXTVAL","SETVAL"})add(name,scalar,PG,1,3,ValueType::Integer,false,false,true,FunctionVolatility::Volatile);
    for(auto name:{"VAR","VARP","STDEV","STDEVP"})add(name,agg,SS,1,1,ValueType::Decimal);
    for(auto name:{"REGEXP_LIKE","JSON_EXISTS","LNNVL","XMLEXISTS"})add(name,scalar,ORA,1,4,ValueType::Boolean);
    for(auto name:{"CONTAINS","FREETEXT"})add(name,scalar,SS,2,3,ValueType::Boolean);
    const auto addProfile = [&](DialectProfile profile, const char *name, RoutineKind kind,
                                std::size_t minimum, std::size_t maximum, FunctionVolatility volatility,
                                const std::shared_ptr<const SqlType> &result, bool strict,
                                std::vector<SqlType> parameters = {},
                                std::vector<RoutineFormalParameter> formals = {},
                                const TableDefinition *(*tableResult)(const LanguageOptions &) = nullptr) {
      OperatorInfo info;
      info.name = name;
      info.kind = kind;
      info.minArguments = minimum;
      info.maxArguments = maximum;
      info.volatility = volatility;
      info.strict = strict;
      info.nativeProfile = profile.extension;
      info.nativeResult = result;
      info.nativeTableResult = tableResult;
      if (!parameters.empty())
        info.nativeParameters = std::make_shared<const std::vector<SqlType>>(std::move(parameters));
      if (!formals.empty())
        info.nativeFormals = std::make_shared<const std::vector<RoutineFormalParameter>>(std::move(formals));
      if (result) info.fixedResult = valueCategory(*result);
      insert(std::move(info), mask(profile.dialect), profile.extension != SqlExtension::TimescaleDb);
    };
    const auto snowflakeType = [](std::string name, Nullability nullability) {
      SqlType type;
      type.opaqueName.push_back(std::move(name));
      type.flavor = "snowflake-semi-structured";
      type.nullability = nullability;
      return std::make_shared<const SqlType>(std::move(type));
    };
    constexpr DialectProfile snowflake{Dialect::Snowflake, SqlExtension::None};
    constexpr auto immutable = FunctionVolatility::Immutable;
    const auto variant = snowflakeType("VARIANT", Nullability::Nullable);
    const auto array = snowflakeType("ARRAY", Nullability::NotNull);
    const auto object = snowflakeType("OBJECT", Nullability::NotNull);
    const auto snowflakeText = nativeType(TypeFamily::VarCharacter);
    const auto booleanResult = nativeType(TypeFamily::Boolean);
    for (auto name : {"PARSE_JSON", "TRY_PARSE_JSON"})
      addProfile(snowflake, name, scalar, 1, 2, immutable, variant, true);
    addProfile(snowflake, "TO_VARIANT", scalar, 1, 1, immutable, variant, true);
    addProfile(snowflake, "TO_JSON", scalar, 1, 1, immutable, snowflakeText, true);
    addProfile(snowflake, "TYPEOF", scalar, 1, 1, immutable, snowflakeText, false);
    addProfile(snowflake, "LAST_QUERY_ID", scalar, 0, 1, FunctionVolatility::Stable, snowflakeText, false);
    for (auto name : {"DATEADD", "TIMEADD", "TIMESTAMPADD"})
      addProfile(snowflake, name, scalar, 3, 3, immutable, {}, true);
    for (auto name : {"TO_TIMESTAMP", "TO_TIMESTAMP_LTZ", "TO_TIMESTAMP_NTZ", "TO_TIMESTAMP_TZ",
                      "TRY_TO_TIMESTAMP", "TRY_TO_TIMESTAMP_LTZ", "TRY_TO_TIMESTAMP_NTZ", "TRY_TO_TIMESTAMP_TZ"})
      addProfile(snowflake, name, scalar, 1, 2, FunctionVolatility::Stable,
                 nativeType(TypeFamily::Timestamp), true);
    for (auto name : {"ARRAY_CONSTRUCT", "ARRAY_CONSTRUCT_COMPACT"})
      addProfile(snowflake, name, scalar, 0, many, immutable, array, false);
    for (auto name : {"OBJECT_CONSTRUCT", "OBJECT_CONSTRUCT_KEEP_NULL"})
      addProfile(snowflake, name, scalar, 0, many, immutable, object, false);
    for (auto name : {"GET", "GET_IGNORE_CASE", "GET_PATH"})
      addProfile(snowflake, name, scalar, 2, 2, immutable, variant, true);
    for (auto name : {"IS_ARRAY", "IS_OBJECT", "IS_BOOLEAN", "IS_VARCHAR", "IS_INTEGER",
                      "IS_DECIMAL", "IS_DOUBLE", "IS_NULL_VALUE"})
      addProfile(snowflake, name, scalar, 1, 1, immutable, booleanResult, true);
    SqlType stamp;
    stamp.family = TypeFamily::Timestamp;
    stamp.timeZone = TimeZoneKind::With;
    const auto timestamp = std::make_shared<const SqlType>(std::move(stamp));
    SqlType decimalType;
    decimalType.family = TypeFamily::Decimal;
    const auto decimal = std::make_shared<const SqlType>(std::move(decimalType));
    const auto &integer = nativeBigint();
    SqlType jsonType;
    jsonType.opaqueName = {"jsonb"};
    const auto json = std::make_shared<const SqlType>(std::move(jsonType));
    SqlType interval, boolean;
    interval.family = TypeFamily::Interval;
    boolean.family = TypeFamily::Boolean;
    constexpr auto volatileCall = FunctionVolatility::Volatile;
    constexpr DialectProfile cockroach{Dialect::PostgreSQL, SqlExtension::CockroachDb};
    constexpr DialectProfile openGauss{Dialect::PostgreSQL, SqlExtension::OpenGauss};
    constexpr DialectProfile timescale{Dialect::PostgreSQL, SqlExtension::TimescaleDb};
    constexpr DialectProfile turso{Dialect::SQLite, SqlExtension::Turso};
    constexpr DialectProfile manticore{Dialect::MySQL, SqlExtension::ManticoreSearch};
    constexpr DialectProfile redshift{Dialect::PostgreSQL, SqlExtension::Redshift};
    SqlType superType;
    superType.opaqueName = {"super"};
    superType.flavor = "redshift-super";
    const auto super = std::make_shared<const SqlType>(std::move(superType));
    SqlType redshiftText;
    redshiftText.family = TypeFamily::VarCharacter;
    const auto varcharResult = std::make_shared<const SqlType>(redshiftText);
    redshiftText.nullability = Nullability::NotNull;
    const auto serializedText = std::make_shared<const SqlType>(std::move(redshiftText));
    SqlType varbyte;
    varbyte.family = TypeFamily::VarBinary;
    varbyte.lengthUnit = LengthUnit::Bytes;
    varbyte.flavor = "redshift-varbyte";
    SqlType redshiftInteger;
    redshiftInteger.family = TypeFamily::Integer;
    redshiftInteger.bits = 32;
    const auto integerResult = std::make_shared<const SqlType>(std::move(redshiftInteger));
    constexpr auto pure = FunctionVolatility::Immutable;
    addProfile(redshift, "JSON_PARSE", scalar, 1, 1, pure, super, true);
    addProfile(redshift, "CAN_JSON_PARSE", scalar, 1, 1, pure, nativeType(TypeFamily::Boolean), true);
    addProfile(redshift, "JSON_SERIALIZE", scalar, 1, 1, pure, serializedText, false);
    addProfile(redshift, "JSON_SERIALIZE_TO_VARBYTE", scalar, 1, 1, pure,
               std::make_shared<const SqlType>(std::move(varbyte)), false);
    addProfile(redshift, "JSON_TYPEOF", scalar, 1, 1, pure, varcharResult, false);
    for (auto name : {"JSON_SIZE", "GET_ARRAY_LENGTH"})
      addProfile(redshift, name, scalar, 1, 1, pure, integerResult, true);
    addProfile(redshift, "ARRAY", scalar, 0, many, pure, super, false);
    addProfile(redshift, "ARRAY_CONCAT", scalar, 2, 2, pure, super, true);
    addProfile(redshift, "ARRAY_FLATTEN", scalar, 1, 1, pure, super, true);
    addProfile(redshift, "SPLIT_TO_ARRAY", scalar, 1, 2, pure, super, true);
    SqlType processingTimestamp;
    processingTimestamp.family = TypeFamily::Timestamp;
    processingTimestamp.timeZone = TimeZoneKind::Local;
    processingTimestamp.precision = 3;
    addProfile({Dialect::Flink}, "PROCTIME", scalar, 0, 0, volatileCall,
               std::make_shared<const SqlType>(std::move(processingTimestamp)), false);
    constexpr DialectProfile oscar{Dialect::Oracle, SqlExtension::Oscar};
    addProfile(oscar, "VERSION", scalar, 0, 0, FunctionVolatility::Stable,
               nativeType(TypeFamily::String), false);
    constexpr DialectProfile doltgres{Dialect::PostgreSQL, SqlExtension::Doltgres};
    addProfile(doltgres, "HASHOF", scalar, 1, 1, FunctionVolatility::Stable,
               nativeType(TypeFamily::String), true);
    addProfile(doltgres, "DOLT_COMMIT", scalar, 1, 64, volatileCall,
               nativeType(TypeFamily::String), false);
    addProfile(doltgres, "DOLT_BRANCH", scalar, 1, 64, volatileCall, integer, false);
    addProfile(doltgres, "DOLT_CHECKOUT", scalar, 1, 64, volatileCall, {}, false);
    addProfile(manticore, "MATCH", scalar, 1, 1, FunctionVolatility::Stable,
               nativeType(TypeFamily::Boolean), false);
    addProfile(manticore, "WEIGHT", scalar, 0, 0, FunctionVolatility::Stable, integer, false);
    addProfile(timescale, "TIME_BUCKET", scalar, 2, 5, FunctionVolatility::Immutable, {}, true);
    const auto binary = nativeType(TypeFamily::Binary);
    const auto real = nativeType(TypeFamily::Floating);
    for (const auto name : {"VECTOR", "VECTOR32", "VECTOR64"})
      addProfile(turso, name, scalar, 1, 1, FunctionVolatility::Immutable, binary, false);
    addProfile(turso, "VECTOR_EXTRACT", scalar, 1, 1, FunctionVolatility::Immutable,
               nativeType(TypeFamily::String), false);
    addProfile(turso, "VECTOR_DISTANCE_COS", scalar, 2, 2, FunctionVolatility::Immutable, real, false);
    addProfile(turso, "VECTOR_DISTANCE_L2", scalar, 2, 2, FunctionVolatility::Immutable, real, false);
    addProfile(cockroach, "FOLLOWER_READ_TIMESTAMP", scalar, 0, 0, volatileCall, timestamp, true);
    addProfile(cockroach, "WITH_MAX_STALENESS", scalar, 1, 2, volatileCall, timestamp, true, {interval, boolean});
    addProfile(cockroach, "WITH_MIN_TIMESTAMP", scalar, 1, 2, volatileCall, timestamp, true, {*timestamp, boolean});
    addProfile(cockroach, "CLUSTER_LOGICAL_TIMESTAMP", scalar, 0, 0, volatileCall, decimal, true);
    addProfile(cockroach, "HLC_TO_TIMESTAMP", scalar, 1, 1, FunctionVolatility::Immutable, timestamp, true, {*decimal});
    addProfile(cockroach, "UNIQUE_ROWID", scalar, 0, 0, volatileCall, integer, true);
    addProfile(cockroach, "UNORDERED_UNIQUE_ROWID", scalar, 0, 0, volatileCall, integer, true);
    addProfile(cockroach, "JSON_OBJECT_AGG", agg, 2, 2, FunctionVolatility::Stable, json, false);
    addProfile(cockroach, "JSONB_OBJECT_AGG", agg, 2, 2, FunctionVolatility::Stable, json, false);

    SqlType integer32 = *integer;
    integer32.bits = 32;
    const auto int32 = std::make_shared<const SqlType>(std::move(integer32));
    SqlType textType;
    textType.family = TypeFamily::String;
    const auto text = std::make_shared<const SqlType>(std::move(textType));
    addProfile(openGauss, "PG_GET_TABLEDEF", scalar, 1, 1, FunctionVolatility::Stable, text, true);
    addProfile(openGauss, "WORKING_VERSION_NUM", scalar, 0, 0, volatileCall, int32, true);
    addProfile(openGauss, "INSTR", scalar, 2, 4, FunctionVolatility::Immutable, int32, true,
               {*text, *text, *int32, *int32});

    constexpr DialectProfile mariaOracle{Dialect::MariaDB, SqlExtension::MariaDbOracle};
    addProfile(mariaOracle, "DECODE", scalar, 3, many, FunctionVolatility::Immutable, {}, false);

    addProfile({Dialect::H2}, "ROWNUM", scalar, 0, 0, FunctionVolatility::Volatile, integer, false);
    SqlType h2Double;
    h2Double.family = TypeFamily::Floating;
    h2Double.bits = 64;
    addProfile({Dialect::H2}, "LOG", scalar, 1, 2, FunctionVolatility::Immutable, std::make_shared<const SqlType>(std::move(h2Double)), false);
    addProfile({Dialect::H2}, "ARRAY_SLICE", scalar, 3, 3, FunctionVolatility::Immutable, {}, false);
    constexpr DialectProfile h2Oracle{Dialect::H2, SqlExtension::H2Oracle};
    addProfile(h2Oracle, "SYSDATE", scalar, 0, 0, FunctionVolatility::Stable, {}, false);
    addProfile(h2Oracle, "SYSTIMESTAMP", scalar, 0, 1, FunctionVolatility::Stable, {}, false);
    addProfile(h2Oracle, "HEXTORAW", scalar, 1, 1, FunctionVolatility::Immutable,
               {}, true);

    constexpr DialectProfile edb{Dialect::PostgreSQL, SqlExtension::EdbAdvancedServer};
    SqlType edbSystemDate;
    edbSystemDate.family = TypeFamily::Timestamp;
    edbSystemDate.precision = 0;
    edbSystemDate.timeZone = TimeZoneKind::Without;
    edbSystemDate.nullability = Nullability::NotNull;
    addProfile(edb, "SYSDATE", scalar, 0, 0, FunctionVolatility::Stable,
               std::make_shared<const SqlType>(edbSystemDate), false);
    addProfile(edb, "NVL", scalar, 2, 2, FunctionVolatility::Immutable, {}, false);
    addProfile({Dialect::PostgreSQL, SqlExtension::HighGo}, "NVL", scalar, 2, 2,
               FunctionVolatility::Immutable, {}, false);
    addProfile(edb, "NVL2", scalar, 3, 3, FunctionVolatility::Immutable, {}, false);
    addProfile(edb, "DECODE", scalar, 3, many, FunctionVolatility::Immutable, {}, false);
    addProfile(edb, "SYS_CONNECT_BY_PATH", scalar, 2, 2, FunctionVolatility::Immutable, text, false);
    addProfile({Dialect::Exasol, SqlExtension::None}, "SYS_CONNECT_BY_PATH", scalar, 2, 2,
               FunctionVolatility::Stable, text, false);

    constexpr DialectProfile dameng{Dialect::Oracle, SqlExtension::Dameng};
    auto nullableInteger = *integer;
    nullableInteger.nullability = Nullability::Nullable;
    const auto identityValue = std::make_shared<const SqlType>(std::move(nullableInteger));
    for (const auto name : {"IDENT_CURRENT", "IDENT_SEED", "IDENT_INCR"})
      addProfile(dameng, name, scalar, 1, 1, volatileCall, identityValue, false, {*text});
    for (const auto name : {"SCOPE_IDENTITY", "GLOBAL_IDENTITY"})
      addProfile(dameng, name, scalar, 0, 0, volatileCall, identityValue, false);

    constexpr DialectProfile yugabyte{Dialect::PostgreSQL, SqlExtension::YugabyteDb};
    constexpr auto stable = FunctionVolatility::Stable;
    const auto uuid = nativeType(TypeFamily::Unknown, "uuid");
    const auto oid = nativeType(TypeFamily::Unknown, "oid");
    const auto record = nativeType(TypeFamily::Unknown, "record");
    const auto varchar = nativeType(TypeFamily::VarCharacter);
    const auto boolType = std::make_shared<const SqlType>(boolean);
    addProfile(yugabyte, "YB_SERVERS", RoutineKind::TableFunction, 0, 0, volatileCall, record, true,
               {}, {}, yugabyteServersResult);
    addProfile(yugabyte, "YB_TABLE_PROPERTIES", scalar, 1, 1, stable, record, true, {*oid},
               {{"table_oid", false, false, true, "oid"}}, yugabyteTablePropertiesResult);
    addProfile(yugabyte, "YB_HASH_CODE", scalar, 1, many, FunctionVolatility::Immutable, int32, false);
    addProfile(yugabyte, "YB_IS_LOCAL_TABLE", scalar, 1, 1, stable, boolType, true, {*oid});
    addProfile(yugabyte, "YB_IS_DATABASE_COLOCATED", scalar, 0, 1, stable, boolType, true,
               {boolean}, {{"check_legacy", true, false, true, "boolean"}});
    addProfile(yugabyte, "YB_CATALOG_VERSION", scalar, 0, 0, volatileCall, integer, true);
    addProfile(yugabyte, "YB_GET_CURRENT_TRANSACTION", scalar, 0, 0, volatileCall, uuid, true);
    for (auto name : {"YB_SERVER_CLOUD", "YB_SERVER_REGION", "YB_SERVER_ZONE"})
      addProfile(yugabyte, name, scalar, 0, 0, stable, varchar, true);
    return out;
  }();
  return entries;
}

const Entry *operatorVariant(DialectProfile profile, const Entries &variants) {
  const Entry *family = nullptr;
  for (const auto &entry : variants) {
    if (!(entry.dialects & mask(profile.dialect))) continue;
    if (entry.info.nativeProfile == profile.extension) return &entry;
    if (entry.info.nativeProfile == SqlExtension::None) family = &entry;
  }
  return family;
}
const Entry *operatorVariant(DialectProfile profile, const std::string &name) {
  const auto &entries = registry();
  const auto found = entries.find(name);
  return found == entries.end() ? nullptr : operatorVariant(profile, found->second);
}

TypeResolution db2AggregateType(std::string_view name, const SqlType &input,
                                const Db2AggregateOptions &options) {
  TypeResolution result;
  auto &type = result.type;
  type.nullability = Nullability::Nullable;
  const auto integer = [&](std::optional<int> bits) {
    type.family = TypeFamily::Integer;
    type.bits = bits;
    type.unsignedInteger = false;
  };
  const auto decimal = [&](std::optional<int> precision, std::optional<int> scale) {
    type.family = TypeFamily::Decimal;
    type.precision = precision;
    type.scale = scale;
    type.unsignedInteger = false;
  };
  if (name == "COUNT" || name == "COUNT_BIG") {
    if (name == "COUNT_BIG" || options.largeAggregation == true) decimal(31, 0);
    else if (options.largeAggregation == false) integer(32);
    else type.family = TypeFamily::Numeric;
    type.nullability = Nullability::NotNull;
    return result;
  }
  if (name == "MIN" || name == "MAX") {
    type = input;
    type.nullability = Nullability::Nullable;
    if (input.arrayDimensions || (input.opaqueName.size() == 1 &&
        (input.opaqueName.front() == "CLOB" || input.opaqueName.front() == "DBCLOB" ||
         input.opaqueName.front() == "BLOB" || input.opaqueName.front() == "XML")))
      result.error = "Db2 " + std::string(name) + " does not accept this argument type";
    return result;
  }
  if (name != "SUM" && name != "AVG") return result;
  const bool average = name == "AVG";
  if (input.arrayDimensions) {
    result.error = "Db2 " + std::string(name) + " requires a scalar numeric argument";
    return result;
  }
  switch (input.family) {
  case TypeFamily::Unknown:
    if (input.opaqueName.size() == 1 && input.opaqueName.front() == "DECFLOAT") {
      type.opaqueName = {"DECFLOAT"};
      type.opaqueArguments = {std::to_string(int(TokenKind::Number)) + ":34"};
    }
    break;
  case TypeFamily::Null:
    break;
  case TypeFamily::Integer:
    if (average && options.largeAggregation == true) decimal(31, 6);
    else if (average && !options.largeAggregation) type.family = TypeFamily::Numeric;
    else if (input.bits == 64 || options.largeAggregation == true) integer(64);
    else if (input.bits && options.largeAggregation == false) integer(32);
    else integer({});
    break;
  case TypeFamily::Decimal: {
    // Unknown settings preserve known scale (SUM) and leave the affected
    // precision or scale unset until the connection supplies its rules.
    if (!options.decimalMode || !input.precision || !input.scale ||
        *input.precision < 1 || *input.precision > 31 ||
        *input.scale < 0 || *input.scale > *input.precision) {
      decimal({}, average ? std::optional<int>{} : input.scale);
      break;
    }
    const int p = *input.precision, s = *input.scale;
    const auto mode = *options.decimalMode;
    const bool shortDecimal = mode == Db2DecimalMode::Dec15 && p <= 15;
    if (average) {
      const int digits = mode == Db2DecimalMode::Default ? 31 : shortDecimal ? 15 : 28;
      decimal(shortDecimal ? 15 : 31, std::max(0, digits - p + s));
    } else {
      decimal(shortDecimal ? 15 : mode == Db2DecimalMode::Default ? 31 : std::min(31, p + 10), s);
    }
    break;
  }
  case TypeFamily::Floating:
    type.family = TypeFamily::Floating;
    type.bits = 64;
    break;
  case TypeFamily::Numeric:
    type.family = TypeFamily::Numeric;
    break;
  case TypeFamily::Boolean:
    if (average) {
      integer(64);
      break;
    }
    [[fallthrough]];
  default:
    result.error = "Db2 " + std::string(name) + " requires a numeric argument";
    break;
  }
  return result;
}
} // namespace
bool postgresRegexMatchOperator(std::string_view op) {
  return op == "~" || op == "~*" || op == "!~" || op == "!~*";
}
bool postgresSimilarMatchOperator(std::string_view op) {
  return op == "SIMILAR TO" || op == "NOT SIMILAR TO";
}
bool postgresCatalogOperatorsFirst(const NameResolutionContext &names) {
  if (names.postgresSearchPathUnknown) return false;
  if (!names.postgresSearchPath) return true;
  const auto &path = *names.postgresSearchPath;
  const auto catalog = std::find_if(path.begin(), path.end(), [](const auto &entry) {
    return entry.name == "pg_catalog";
  });
  // Unlisted pg_catalog is implicitly searched before the configured schemas.
  return catalog == path.end() || catalog == path.begin();
}
const TableDefinition *postgresCompositeDefinition(const ModelProgram &program,
    const ModelExpression &expression, const LanguageOptions &options, const ModelStatement *current) {
  if (expression.postgresCompositeResult)
    return expression.postgresCompositeArray ? nullptr : expression.postgresCompositeResult.get();
  if (expression.rowBinding) {
    const auto &binding = *expression.rowBinding;
    const auto &owner = current && current->id == binding.scope
        ? *current : program.queries.at(binding.scope - 1);
    return binding.table < owner.tables.size() ? owner.tables[binding.table].definition.get() : nullptr;
  }
  if (expression.kind == ExprKind::Call && expression.routineResolved && expression.routineSchema == "pg_catalog") {
    const auto builtin = builtinOperator(program.sourceProfile(), expression.name,
                                         expression.nameQuoted, expression.argumentCount());
    if (builtin && builtin->nativeTableResult) return builtin->nativeTableResult(options);
  }
  return nullptr;
}
bool postgresOverlapOrRangeOperator(std::string_view op) {
  return op == "&&" || op == "&<" || op == "&>" || op == "-|-";
}
TypeResolution resolveAggregateType(Dialect dialect, std::string_view function, const SqlType &input,
                                    const Db2AggregateOptions &db2) {
  const auto name = asciiUpper(function);
  if (dialect == Dialect::Db2) return db2AggregateType(name, input, db2);
  if (dialect == Dialect::Firebird && (name == "SUM" || name == "AVG" || name == "MIN" || name == "MAX"))
    return firebirdAggregateType(name, input, true);
  TypeResolution out;auto &type=out.type;type.nullability=Nullability::Nullable;
  auto integer=[&](int bits){type.family=TypeFamily::Integer;type.bits=bits;type.unsignedInteger=false;};
  auto decimal=[&]{type.family=TypeFamily::Decimal;};
  auto floating=[&](int bits){type.family=TypeFamily::Floating;type.bits=bits;};
  if(name=="COUNT" || name=="COUNT_BIG") {
    if(dialect==Dialect::Oracle)decimal();
    else if(dialect==Dialect::SQLServer)integer(name=="COUNT_BIG"?64:32);
    else {integer(64);if(isMySqlDialect(dialect))type.unsignedInteger.reset();}
    type.nullability=dialect==Dialect::SQLServer?Nullability::Unknown:Nullability::NotNull;return out;
  }
  if(name=="TOTAL" && dialect==Dialect::SQLite){floating(64);type.nullability=Nullability::NotNull;return out;}
  if(name=="MIN" || name=="MAX") {
    if(dialect==Dialect::MySQL || dialect==Dialect::SQLServer)type=input;
    else if(dialect==Dialect::PostgreSQL && (input.family==TypeFamily::Integer || input.family==TypeFamily::Floating || input.family==TypeFamily::Date || input.family==TypeFamily::Time || input.family==TypeFamily::Timestamp || input.family==TypeFamily::Decimal)) {
      type=input;type.precision.reset();type.scale.reset();
    }
    type.nullability=Nullability::Nullable;return out;
  }
  if(name!="SUM" && name!="AVG")return out;
  if(dialect==Dialect::SQLite) {if(name=="AVG")floating(64);else type.family=TypeFamily::Numeric;return out;}
  const bool pg=dialect==Dialect::PostgreSQL,ms=dialect==Dialect::SQLServer;
  if (dialect == Dialect::Trino && !input.arrayDimensions) {
    if (input.family == TypeFamily::Integer) {
      if (name == "SUM") integer(64);
      else floating(64);
    } else if (input.family == TypeFamily::Decimal) {
      decimal();
      type.precision = name == "SUM" ? std::optional<int>{38} : input.precision;
      type.scale = input.scale;
    } else if (input.family == TypeFamily::Floating && input.bits) {
      floating(*input.bits);
    }
    return out;
  }
  const bool numeric=input.family==TypeFamily::Integer || input.family==TypeFamily::Decimal || input.family==TypeFamily::Floating || input.family==TypeFamily::Numeric;
  if((pg || ms) && input.family!=TypeFamily::Unknown && input.family!=TypeFamily::Null &&
      ((!numeric && !(pg && input.family==TypeFamily::Interval)) || input.arrayDimensions || input.sqliteAffinity ||
       (ms && input.family==TypeFamily::Integer && input.bits==1))) {
    out.error="no matching known native "+name+" overload for this argument type";return out;
  }
  if(input.arrayDimensions || input.sqliteAffinity || input.family==TypeFamily::Unknown || input.family==TypeFamily::Null)return out;
  if(pg) {
    if(input.family==TypeFamily::Integer) {
      if(name=="AVG" || input.bits==64)decimal();
      else if(input.bits && *input.bits<=32)integer(64);
      else type.family=TypeFamily::Numeric;
    } else if(input.family==TypeFamily::Decimal)decimal();
    else if(input.family==TypeFamily::Floating) {if(name=="AVG")floating(64);else if(input.bits)floating(*input.bits);else type.family=TypeFamily::Floating;}
    else if(input.family==TypeFamily::Interval)type.family=TypeFamily::Interval;
    else if(input.family==TypeFamily::Numeric)type.family=TypeFamily::Numeric;
  } else if(ms) {
    if(input.family==TypeFamily::Integer) {if(input.bits)integer(*input.bits<=32?32:64);else type.family=TypeFamily::Integer;}
    else if(input.family==TypeFamily::Decimal) {decimal();type.precision=38;if(input.scale)type.scale=name=="AVG"?std::max(6,*input.scale):*input.scale;}
    else if(input.family==TypeFamily::Floating)floating(64);
    else if(input.family==TypeFamily::Numeric)type.family=TypeFamily::Numeric;
  } else if(dialect==Dialect::MySQL) {
    if(input.family==TypeFamily::Integer || input.family==TypeFamily::Decimal)decimal();
    else if(input.family==TypeFamily::Floating)floating(64);
    else type.family=TypeFamily::Numeric; // implicit input conversion / SQL-mode facts are not known
  } else if(dialect==Dialect::Oracle) {
    if(input.family==TypeFamily::Decimal || input.family==TypeFamily::Integer)decimal();
    else if(input.family==TypeFamily::Floating){type=input;type.nullability=Nullability::Nullable;}
  }
  return out;
}
std::optional<OperatorInfo> builtinOperator(Dialect dialect, const std::vector<std::string> &name,
    const std::vector<bool> &quoted, std::size_t arguments) {
  return builtinOperator({dialect, SqlExtension::None}, name, quoted, arguments);
}
std::optional<OperatorInfo> builtinOperator(DialectProfile profile,
    const std::vector<std::string>& name,const std::vector<bool>& quoted,std::size_t arguments) {
  const auto dialect = profile.dialect;
  if(name.empty() || name.size()>2)return {};
  const auto last=name.size()-1;
  const auto uppercaseName = asciiUpper(name[last]);
  if (dialect == Dialect::SQLServer && last < quoted.size() && quoted[last] &&
      (uppercaseName == "JSON_OBJECT" || uppercaseName == "JSON_ARRAY" ||
       uppercaseName == "STRING_AGG" || sqlServerExactPercentile(uppercaseName) ||
       sqlServerApproxPercentile(uppercaseName))) return {};
  if(last<quoted.size() && quoted[last] && canonicalIdentifier(dialect,name[last],false)!=name[last])return {};
  const bool qualified=name.size()==2;
  const bool nativeSchema = qualified && ((dialect == Dialect::PostgreSQL && name[0] == "pg_catalog") ||
                                           (dialect == Dialect::Db2 && name[0] == "SYSIBM"));
  if (qualified && !nativeSchema) return {};
  const auto *entry = profile.extension == SqlExtension::EdbAdvancedServer && uppercaseName == "DECODE" &&
      (qualified || arguments == 2) ? operatorVariant({dialect, SqlExtension::None}, uppercaseName)
                                  : operatorVariant(profile, uppercaseName);
  if (!entry || (qualified && !entry->nativeQualified)) return {};
  auto out = entry->info;
  if (dialect == Dialect::SQLServer && sqlServerExactPercentile(out.name)) {
    out.kind = RoutineKind::Window;
    out.volatility = FunctionVolatility::Volatile;
  }
  if (dialect == Dialect::SQLServer && out.name == "STRING_AGG")
    out.volatility = FunctionVolatility::Volatile;
  if(out.name=="CURRENT_DATE")out.maxArguments=0;
  if(out.name=="GROUPING")out.maxArguments=(dialect==Dialect::Oracle || dialect==Dialect::SQLServer)?1:dialect==Dialect::PostgreSQL?31:64;
  if ((dialect == Dialect::Db2 || dialect == Dialect::Firebird) && out.name == "COALESCE") out.minArguments = 2;
  if (dialect == Dialect::Trino && out.name == "MAP" && arguments != 0) out.minArguments = 2;
  if (dialect == Dialect::Db2 && qualified && out.kind == RoutineKind::Window) return {};
  if(dialect==Dialect::Oracle && out.name=="REPLACE")out.minArguments=2;
  if(out.name=="ROUND") {out.maxArguments=dialect==Dialect::SQLServer?3:2;if(dialect==Dialect::SQLServer)out.minArguments=2;}
  if(dialect==Dialect::PostgreSQL && out.name=="NOW")out.maxArguments=0;
  if(dialect==Dialect::PostgreSQL && out.name=="RANDOM")out.maxArguments=2;
  if(dialect==Dialect::SQLServer && out.name=="AVG") {out.fixedResult=ValueType::Unknown;out.resultFromFirst=true;}
  if(dialect==Dialect::SQLite && (out.name=="MIN" || out.name=="MAX") && arguments>1) {
    out.kind=RoutineKind::Scalar;out.minArguments=2;out.maxArguments=many;
  }
  return out;
}
std::vector<OperatorInfo> builtinOperators(Dialect dialect) {
  return builtinOperators({dialect, SqlExtension::None});
}
std::vector<OperatorInfo> builtinOperators(DialectProfile profile) {
  const auto dialect = profile.dialect;
  std::vector<OperatorInfo> out;
  for (const auto &entry : registry()) {
    const auto *variant = operatorVariant(profile, entry.second);
    if (!variant) continue;
    auto info = variant->info;
    if (dialect == Dialect::SQLServer && sqlServerExactPercentile(info.name)) {
      info.kind = RoutineKind::Window;
      info.volatility = FunctionVolatility::Volatile;
    }
    if (dialect == Dialect::SQLServer && info.name == "STRING_AGG")
      info.volatility = FunctionVolatility::Volatile;
    out.push_back(std::move(info));
  }
  return out;
}
bool builtinAcceptsDistinct(Dialect dialect,std::string_view spelling) {
  if (!isMySqlDialect(dialect)) return true;
  const auto name=asciiUpper(std::string(spelling));
  if (name=="BIT_AND" || name=="BIT_OR" || name=="BIT_XOR" || name=="JSON_OBJECTAGG") return false;
  if (name=="JSON_ARRAYAGG") return dialect==Dialect::MariaDB || dialect==Dialect::OceanBase;
  if (name=="STD" || name=="STDDEV" || name=="STDDEV_POP" || name=="STDDEV_SAMP" ||
      name=="VARIANCE" || name=="VAR_POP" || name=="VAR_SAMP") return dialect==Dialect::TiDB;
  if (dialect!=Dialect::OceanBase) {
    if (const auto *entry = operatorVariant({dialect, SqlExtension::None}, name);
        entry && entry->info.kind != RoutineKind::Aggregate) return false;
  }
  return true;
}
bool nativeFunctionNeedsAdjacentParen(Dialect dialect,std::string_view spelling) {
  if (dialect==Dialect::TiDB) {
    // TiDB's btFuncTokenMap differs from MySQL's function token group.
    static const std::unordered_set<std::string> names{
        "BIT_AND","BIT_OR","BIT_XOR","CAST","COUNT","APPROX_COUNT_DISTINCT","APPROX_PERCENTILE",
        "CURDATE","CURTIME","DATE_ADD","DATE_SUB","EXTRACT","GROUP_CONCAT","MAX","MID","MIN",
        "NOW","POSITION","STD","STDDEV","STDDEV_POP","STDDEV_SAMP","SUBSTR","SUBSTRING","SUM",
        "SYSDATE","TRANSLATE","TRIM","VARIANCE","VAR_POP","VAR_SAMP"};
    return names.count(asciiUpper(std::string(spelling)));
  }
  if (dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB) return false;
  // Pinned MySQL 8.4 lex.h SG_FUNCTIONS / MariaDB 11.4 sql_functions.
  static const std::unordered_set<std::string> shared{
      "ADDDATE","BIT_AND","BIT_OR","BIT_XOR","CAST","COUNT","CURDATE","CURTIME",
      "DATE_ADD","DATE_SUB","EXTRACT","GROUP_CONCAT","JSON_ARRAYAGG","JSON_OBJECTAGG",
      "MAX","MID","MIN","NOW","POSITION","SESSION_USER","STD","STDDEV","STDDEV_POP",
      "STDDEV_SAMP","SUBDATE","SUBSTR","SUBSTRING","SUM","SYSTEM_USER","TRIM",
      "VARIANCE","VAR_POP","VAR_SAMP"};
  const auto name=asciiUpper(std::string(spelling));
  if (shared.count(name)) return true;
  if (dialect==Dialect::MySQL) return name=="SYSDATE" || name=="ST_COLLECT";
  static const std::unordered_set<std::string> maria{
      "CUME_DIST","DENSE_RANK","FIRST_VALUE","LAG","LEAD","MEDIAN","NTH_VALUE","NTILE",
      "PERCENT_RANK","PERCENTILE_CONT","PERCENTILE_DISC","RANK","TRIM_ORACLE"};
  return maria.count(name);
}
bool builtinAcceptsDistinctAll(Dialect dialect,std::string_view spelling) {
  const auto name=asciiUpper(std::string(spelling));
  if (dialect==Dialect::MySQL || dialect==Dialect::MariaDB || dialect==Dialect::TiDB) {
    if (name=="SUM" || name=="AVG" || name=="MIN" || name=="MAX") return true;
  }
  return dialect==Dialect::TiDB && (name=="GROUP_CONCAT" || name=="STD" || name=="STDDEV" ||
      name=="STDDEV_POP" || name=="STDDEV_SAMP" || name=="VARIANCE" || name=="VAR_POP" || name=="VAR_SAMP");
}
RoutineKind callKind(const ModelExpression& e,Dialect dialect) {
  if(e.kind==ExprKind::AggregateFilter)return RoutineKind::Aggregate;
  if(e.kind!=ExprKind::Call || e.oracleCollectionSubscript)return RoutineKind::Unknown;
  if(e.postgresJson)return RoutineKind::Scalar;
  if(e.routineResolved)return e.routineKind;
  auto op=builtinOperator(dialect,e.name,e.nameQuoted,e.argumentCount());
  return op ? op->kind : e.aggregateInputOrder ? RoutineKind::Aggregate : RoutineKind::Unknown;
}
FunctionVolatility callVolatility(const ModelExpression& e,Dialect dialect) {
  if(e.oracleCollectionSubscript)return FunctionVolatility::Unknown;
  if(e.routineResolved)return e.routineVolatility;
  auto op=builtinOperator(dialect,e.name,e.nameQuoted,e.argumentCount());
  return op?op->volatility:FunctionVolatility::Unknown;
}
const char* routineKindName(RoutineKind kind) {
  switch(kind) {
  case RoutineKind::Scalar:return "scalar";
  case RoutineKind::Aggregate:return "aggregate";
  case RoutineKind::Window:return "window";
  case RoutineKind::Procedure:return "procedure";
  case RoutineKind::TableFunction:return "table-function";
  case RoutineKind::TriggerFunction:return "trigger-function";
  case RoutineKind::EventTriggerFunction:return "event-trigger-function";
  default:return "unknown";
  }
}
const char* volatilityName(FunctionVolatility value) {
  switch(value) {
  case FunctionVolatility::Immutable:return "immutable";
  case FunctionVolatility::Stable:return "stable";
  case FunctionVolatility::Volatile:return "volatile";
  default:return "unknown";
  }
}
} // namespace quesail::sql::compiler
