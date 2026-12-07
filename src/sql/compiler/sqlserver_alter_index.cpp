#include "parser.hpp"
#include "sqlserver_alter_index.hpp"
#include <algorithm>
#include <bitset>

namespace quesail::sql::compiler {
namespace {
using Action = SqlServerIndexAction;
using Option = SqlServerIndexOptionKind;
using Compression = SqlServerIndexCompression;
using Abort = SqlServerIndexWaitAbort;
enum class Value { Toggle, Number, Minutes, Compression, Wait };
enum Availability : unsigned { Rebuild = 1, Single = 2, Reorganize = 4, Set = 8, Resume = 16 };
struct OptionSpec {
  Option kind;
  std::string_view name;
  Value value;
  unsigned actions;
  unsigned minimum = 0, maximum = 2147483647;
};
constexpr OptionSpec options[] = {
    {Option::PadIndex, "PAD_INDEX", Value::Toggle, Rebuild},
    {Option::FillFactor, "FILLFACTOR", Value::Number, Rebuild, 1, 100},
    {Option::SortInTempdb, "SORT_IN_TEMPDB", Value::Toggle, Rebuild | Single},
    {Option::IgnoreDupKey, "IGNORE_DUP_KEY", Value::Toggle, Rebuild | Set},
    {Option::StatisticsNoRecompute, "STATISTICS_NORECOMPUTE", Value::Toggle, Rebuild | Set},
    {Option::StatisticsIncremental, "STATISTICS_INCREMENTAL", Value::Toggle, Rebuild},
    {Option::Online, "ONLINE", Value::Toggle, Rebuild | Single},
    {Option::Resumable, "RESUMABLE", Value::Toggle, Rebuild | Single},
    {Option::MaxDuration, "MAX_DURATION", Value::Minutes, Rebuild | Single | Resume, 1, 10080},
    {Option::AllowRowLocks, "ALLOW_ROW_LOCKS", Value::Toggle, Rebuild | Set},
    {Option::AllowPageLocks, "ALLOW_PAGE_LOCKS", Value::Toggle, Rebuild | Set},
    {Option::MaxDop, "MAXDOP", Value::Number, Rebuild | Single | Resume, 0, 32767},
    {Option::DataCompression, "DATA_COMPRESSION", Value::Compression, Rebuild | Single},
    {Option::XmlCompression, "XML_COMPRESSION", Value::Toggle, Rebuild | Single},
    {Option::LobCompaction, "LOB_COMPACTION", Value::Toggle, Reorganize},
    {Option::CompressAllRowGroups, "COMPRESS_ALL_ROW_GROUPS", Value::Toggle, Reorganize},
    {Option::OptimizeForSequentialKey, "OPTIMIZE_FOR_SEQUENTIAL_KEY", Value::Toggle, Set},
    {Option::CompressionDelay, "COMPRESSION_DELAY", Value::Minutes, Set, 0, 10080},
    {Option::WaitAtLowPriority, "WAIT_AT_LOW_PRIORITY", Value::Wait, Resume},
};
constexpr std::string_view actions[] = {"REBUILD", "REORGANIZE", "DISABLE", "SET", "RESUME", "PAUSE", "ABORT"};
constexpr std::string_view compressions[] = {"NONE", "ROW", "PAGE", "COLUMNSTORE", "COLUMNSTORE_ARCHIVE"};
constexpr std::string_view abortModes[] = {"NONE", "SELF", "BLOCKERS"};
} // namespace

std::string_view sqlServerIndexActionName(SqlServerIndexAction action) {
  return actions[static_cast<std::size_t>(action)];
}
std::string_view sqlServerIndexOptionName(SqlServerIndexOptionKind option) {
  return options[static_cast<std::size_t>(option)].name;
}
std::string_view sqlServerIndexCompressionName(SqlServerIndexCompression compression) {
  return compressions[static_cast<std::size_t>(compression)];
}
std::string_view sqlServerIndexWaitAbortName(SqlServerIndexWaitAbort abort) {
  return abortModes[static_cast<std::size_t>(abort)];
}

void Parser::sqlServerAlterIndex(DdlSyntax &ddl) {
  auto result = std::make_shared<SqlServerAlterIndex>();
  auto *probe = nameCompletionProbe_;
  const auto atProbe = [&] { return probe && probe->offset == current().range.begin; };
  const auto words = [&](std::initializer_list<std::string_view> choices) {
    if (!atProbe()) return;
    for (auto choice : choices) probe->keywords.emplace_back(choice);
    probe->keywordPunctuation = true;
  };
  const auto keyword = [&](std::string_view word) {
    words({word});
    expect(word);
  };
  const auto number = [&](unsigned minimum, unsigned maximum) {
    const auto value = ddlUnsignedInteger();
    if (value < minimum || value > maximum) {
      context_.report(DiagnosticCode::InvalidQueryShape, previous().range,
          "index option integer is outside its accepted range");
      throw ParseFailure{};
    }
    return static_cast<unsigned>(value);
  };
  const auto select = [&](const auto &choices, const char *message) -> std::size_t {
    if (atProbe()) {
      for (auto choice : choices) probe->keywords.emplace_back(choice);
      probe->keywordPunctuation = true;
    }
    for (std::size_t i = 0; i < std::size(choices); ++i)
      if (eat(choices[i])) return i;
    fail(message);
  };
  const auto duration = [&](unsigned minimum, unsigned maximum) {
    const auto minutes = number(minimum, maximum);
    words({"MINUTES"});
    return std::make_pair(minutes, eat("MINUTES"));
  };
  const auto wait = [&]() {
    keyword("WAIT_AT_LOW_PRIORITY");
    expect("(");
    keyword("MAX_DURATION");
    expect("=");
    const auto [minutes, unit] = duration(0, 2147483647);
    expect(",");
    keyword("ABORT_AFTER_WAIT");
    expect("=");
    const auto abort = static_cast<Abort>(select(abortModes, "expected an index wait action"));
    if (minutes == 0 && abort == Abort::Self)
      fail("ABORT_AFTER_WAIT = SELF requires a nonzero MAX_DURATION", DiagnosticCode::InvalidQueryShape);
    expect(")");
    return SqlServerIndexWait{minutes, unit, abort};
  };
  const bool indexSite = completionNameAhead();
  if (indexSite) {
    noteReferencedName(NameCompletionKind::SqlServerAlterIndexName);
    words({"ALL"});
  }
  if (!eat("ALL")) ddl.name.push_back(namePart());
  keyword("ON");
  noteReferencedName(NameCompletionKind::SqlServerAlterIndexRelation);
  ddl.indexedTable.push_back(namePart());
  while (eat(".")) {
    if (ddl.indexedTable.size() >= 3)
      fail("ALTER INDEX relation accepts up to three name components");
    if (ddl.indexedTable.size() == 1 && at("."))
      ddl.indexedTable.push_back({context_.ast.intern(""), false, current().range});
    else
      ddl.indexedTable.push_back(namePart(true));
  }
  if (indexSite && probe->kind == NameCompletionKind::SqlServerAlterIndexName)
    for (const auto &part : ddl.indexedTable)
      probe->columnTable.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted));

  result->origin.begin = current().range.begin;
  result->action = static_cast<Action>(select(actions, "expected an ALTER INDEX action"));
  const bool rebuild = result->action == Action::Rebuild;
  const bool reorganize = result->action == Action::Reorganize;
  const bool set = result->action == Action::Set;
  const bool resume = result->action == Action::Resume;
  if (ddl.name.empty() && (resume || result->action == Action::Pause || result->action == Action::Abort))
    fail("resumable index management requires a named index", DiagnosticCode::InvalidQueryShape);
  if (rebuild || reorganize) words({"PARTITION", "WITH"});
  if ((rebuild || reorganize) && eat("PARTITION")) {
    expect("=");
    words({"ALL"});
    if (eat("ALL")) result->allPartitions = true;
    else {
      if (atProbe()) probe->sqlServerIndexPartitionExpression = true;
      result->partition = expression();
      requireScalar(result->partition);
      const auto &partition = context_.ast.expression(result->partition);
      if (partition.kind == ExprKind::Number && partition.value.find_first_not_of("0") == std::string::npos)
        fail("partition numbers start at 1", DiagnosticCode::InvalidQueryShape);
    }
  }
  if (resume || ((rebuild || reorganize) && (result->partition || result->allPartitions))) words({"WITH"});
  if (set || ((rebuild || reorganize || resume) && eat("WITH"))) {
    expect("(");
    const unsigned mode = rebuild ? (result->partition ? Single : Rebuild)
        : reorganize ? Reorganize : set ? Set : Resume;
    std::bitset<std::size(options)> seen, partitioned;
    std::size_t partitionRanges = 0;
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      auto spec = std::end(options);
      for (auto it = std::begin(options); it != std::end(options); ++it) {
        if (!(it->actions & mode)) continue;
        const auto index = static_cast<std::size_t>(it - std::begin(options));
        if (atProbe() && (!seen.test(index) || partitioned.test(index)))
          probe->keywords.emplace_back(it->name);
        if (at(it->name)) spec = it;
      }
      if (atProbe()) probe->keywordPunctuation = true;
      if (spec == std::end(options)) fail("unknown option for this ALTER INDEX action");
      const auto index = static_cast<std::size_t>(spec - std::begin(options));

      SqlServerIndexOption option;
      option.kind = spec->kind;
      if (spec->value == Value::Wait) {
        option.wait = wait();
      } else {
        take();
        expect("=");
        if (spec->value == Value::Toggle) {
          words({"ON", "OFF"});
          const bool enabled = eat("ON");
          if (!enabled) expect("OFF");
          option.value = enabled;
          if (enabled && option.kind == Option::Online && eat("(")) {
            option.wait = wait();
            expect(")");
          }
        } else if (spec->value == Value::Number) {
          option.value = number(spec->minimum, spec->maximum);
        } else if (spec->value == Value::Minutes) {
          const auto [minutes, unit] = duration(spec->minimum, spec->maximum);
          option.value = minutes;
          option.minutes = unit;
        } else {
          option.value = static_cast<Compression>(select(compressions, "expected a data compression mode"));
        }
      }
      if ((option.kind == Option::DataCompression || option.kind == Option::XmlCompression) &&
          (result->allPartitions || result->partition)) {
        words({"ON"});
        if (eat("ON")) {
          keyword("PARTITIONS");
          expect("(");
          do {
            if (partitionRanges++ >= context_.options.limits.columnsPerQuery)
              fail("partition range limit exceeded", DiagnosticCode::ResourceLimit);
            const auto first = number(1, 2147483647);
            std::optional<unsigned> last;
            words({"TO"});
            if (eat("TO")) {
              last = number(first, 2147483647);
            }
            option.partitions.push_back({first, last});
          } while (eat(","));
          expect(")");
        }
      }
      const bool partitionOption = result->allPartitions && !option.partitions.empty();
      if (seen.test(index) && !(partitioned.test(index) && partitionOption))
        fail("ALTER INDEX option specified more than once", DiagnosticCode::InvalidQueryShape);
      seen.set(index);
      partitioned.set(index, partitionOption);
      option.origin = {begin, previous().range.end};
      result->options.push_back(std::move(option));
    } while (eat(","));
    expect(")");
    const auto toggle = [&](Option kind) -> bool {
      for (const auto &option : result->options)
        if (option.kind == kind) return std::get<bool>(option.value);
      return false;
    };
    if (rebuild && toggle(Option::Resumable)) {
      if (ddl.name.empty() || !toggle(Option::Online) || toggle(Option::SortInTempdb))
        fail("resumable rebuild requires one named index, ONLINE = ON and SORT_IN_TEMPDB = OFF",
             DiagnosticCode::InvalidQueryShape);
      result->resumable = true;
    }
    if (rebuild && !result->resumable && seen.test(static_cast<std::size_t>(Option::MaxDuration)))
      fail("rebuild MAX_DURATION requires RESUMABLE = ON", DiagnosticCode::InvalidQueryShape);
  }
  result->origin.end = previous().range.end;
  ddl.sqlServerAlterIndex = std::move(result);
}
} // namespace quesail::sql::compiler
