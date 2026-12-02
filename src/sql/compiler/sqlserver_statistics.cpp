#include "parser.hpp"
#include "sqlserver_syntax.hpp"
#include <algorithm>
#include <array>

namespace navidog::sql::compiler {
namespace {
using Option = SqlServerStatisticsOptionKind;
constexpr std::array<std::string_view, 11> statisticsOptions{
    "FULLSCAN", "SAMPLE", "RESAMPLE", "ALL", "COLUMNS", "INDEX", "NORECOMPUTE",
    "PERSIST_SAMPLE_PERCENT", "INCREMENTAL", "MAXDOP", "AUTO_DROP"};

bool sampleMode(Option option) {
  return option == Option::FullScan || option == Option::Sample || option == Option::Resample;
}
bool statisticsScope(Option option) {
  return option == Option::All || option == Option::Columns || option == Option::Index;
}

bool allowedInCreate(Option option) {
  return option != Option::Resample && !statisticsScope(option);
}
} // namespace

std::string_view sqlServerStatisticsOptionName(SqlServerStatisticsOptionKind kind) {
  return statisticsOptions.at(static_cast<std::size_t>(kind));
}

void Parser::sqlServerStatisticsKeywords(std::initializer_list<std::string_view> choices) {
  if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
  auto &probe = *nameCompletionProbe_;
  for (auto choice : choices) probe.keywords.emplace_back(choice);
  probe.keywordPunctuation = true;
}

QualifiedName Parser::sqlServerStatisticsName(std::size_t maximum) {
  QualifiedName name{namePart()};
  while (eat(".")) {
    if (name.size() >= maximum) fail("statistics name has too many qualified components");
    if (name.size() == 1 && at("."))
      name.push_back({context_.ast.intern(""), false, current().range});
    else
      name.push_back(namePart(true));
  }
  return name;
}

Statement Parser::sqlServerUpdateStatistics() {
  expect("UPDATE");
  expect("STATISTICS");
  Statement statement;
  statement.kind = StatementKind::SqlServerUpdateStatistics;
  auto &statistics = statement.sqlServerUpdateStatistics.emplace();
  const auto namedStatistic = [&] {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    noteReferencedName(NameCompletionKind::SqlServerStatisticsName);
    for (const auto &name : statistics.table)
      nameCompletionProbe_->columnTable.push_back(context_.ast.identifier(name.identifier));
  };
  const auto tableStart = current().range.begin;
  noteReferencedName(NameCompletionKind::SqlServerAlterIndexRelation);
  statistics.table = sqlServerStatisticsName(3);
  statistics.tableOrigin = {tableStart, previous().range.end};

  if (eat("(")) {
    statistics.parenthesized = true;
    do {
      namedStatistic();
      syntaxNode();
      statistics.statistics.push_back(namePart());
    } while (eat(","));
    expect(")");
  } else if (!at("WITH") && nameToken()) {
    namedStatistic();
    sqlServerStatisticsKeywords({"WITH"});
    statistics.statistics.push_back(namePart());
  }
  sqlServerStatisticsKeywords({"WITH"});
  if (eat("WITH")) sqlServerStatisticsOptions(statistics.options, false);
  return statement;
}

Statement Parser::sqlServerCreateStatistics() {
  expect("CREATE");
  expect("STATISTICS");
  Statement statement;
  statement.kind = StatementKind::SqlServerCreateStatistics;
  auto &statistics = statement.sqlServerCreateStatistics.emplace();
  statistics.name = namePart();
  sqlServerStatisticsKeywords({"ON"});
  expect("ON");
  noteReferencedName(NameCompletionKind::SqlServerAlterIndexRelation);
  const auto start = current().range.begin;
  statistics.table = sqlServerStatisticsName(3);
  statistics.tableOrigin = {start, previous().range.end};
  TableSource source;
  source.name = statistics.table;
  source.range = statistics.tableOrigin;
  Relation leaf;
  leaf.range = source.range;
  statement.tables.push_back(std::move(source));
  statement.from = relation(statement, std::move(leaf));
  expect("(");
  do {
    syntaxNode();
    noteTableColumn(statistics.table);
    statistics.columns.push_back(namePart());
  } while (eat(","));
  expect(")");
  sqlServerStatisticsKeywords({"WHERE", "WITH"});
  if (eat("WHERE")) {
    const auto filterStart = current().range.begin;
    statistics.filter = expression();
    requireScalar(statistics.filter);
    const bool completing = nameCompletionProbe_ && nameCompletionProbe_->offset >= filterStart &&
                            nameCompletionProbe_->offset < previous().range.end;
    if (!completing && !validSqlServerIndexFilter(statistics.filter,
        [&](ExprId id) -> const Expr & { return context_.ast.expression(id); }))
      fail("filtered statistics require column comparisons joined by AND and literal operands");
    sqlServerStatisticsKeywords({"WITH"});
  }
  if (eat("WITH")) sqlServerStatisticsOptions(statistics.options, true);
  return statement;
}

Statement Parser::sqlServerDropStatistics() {
  expect("DROP");
  expect("STATISTICS");
  Statement statement;
  statement.kind = StatementKind::SqlServerDropStatistics;
  do {
    syntaxNode();
    const auto start = current().range.begin;
    noteReferencedName(NameCompletionKind::SqlServerDropStatisticsName);
    auto name = sqlServerStatisticsName(4);
    if (name.size() < 2) fail("DROP STATISTICS requires a table or view and a statistics name");
    const auto statisticName = name.back();
    name.pop_back();
    if (context_.ast.identifier(name.back().identifier).empty())
      fail("DROP STATISTICS requires a table or view name");
    statement.sqlServerDropStatistics.push_back(
        {std::move(name), statisticName, {start, statisticName.range.end}, statisticName.range});
  } while (eat(","));
  return statement;
}

void Parser::sqlServerStatisticsOptions(std::vector<SqlServerStatisticsOption> &options, bool create) {
  do {
    syntaxNode();
    const auto start = current().range.begin;
    if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
      for (std::size_t i = 0; i < statisticsOptions.size(); ++i) {
        const auto option = static_cast<Option>(i);
        if (create && !allowedInCreate(option)) continue;
        const auto alreadyChosen = [&](const auto &chosen) {
          return chosen.kind == option || (sampleMode(chosen.kind) && sampleMode(option)) ||
                 (statisticsScope(chosen.kind) && statisticsScope(option));
        };
        if (std::none_of(options.begin(), options.end(), alreadyChosen))
          nameCompletionProbe_->keywords.emplace_back(statisticsOptions[i]);
      }
      nameCompletionProbe_->keywordPunctuation = true;
    }
    const auto selected = std::find_if(statisticsOptions.begin(), statisticsOptions.end(),
                                       [&](auto option) { return at(option); });
    if (selected == statisticsOptions.end())
      fail("expected a supported statistics option");
    take();
    SqlServerStatisticsOption option;
    option.kind = static_cast<Option>(selected - statisticsOptions.begin());
    if (create && !allowedInCreate(option.kind))
      fail("this option is available only for UPDATE STATISTICS");
    switch (option.kind) {
    case Option::Sample: {
      const auto size = ddlUnsignedInteger();
      sqlServerStatisticsKeywords({"PERCENT", "ROWS"});
      const bool percent = eat("PERCENT");
      if (!percent) expect("ROWS");
      option.value = SqlServerStatisticsSample{size, percent};
      break;
    }
    case Option::Resample:
      sqlServerStatisticsKeywords({"ON PARTITIONS"});
      if (eat("ON")) {
        sqlServerStatisticsKeywords({"PARTITIONS"});
        expect("PARTITIONS");
        expect("(");
        SqlServerStatisticsPartitions partitions;
        do {
          syntaxNode();
          const auto first = ddlUnsignedInteger();
          sqlServerStatisticsKeywords({"TO"});
          const auto last = eat("TO") ? std::optional<std::uint64_t>(ddlUnsignedInteger()) : std::nullopt;
          partitions.emplace_back(first, last);
        } while (eat(","));
        expect(")");
        option.value = std::move(partitions);
      }
      break;
    case Option::PersistSamplePercent:
    case Option::Incremental:
    case Option::AutoDrop:
      expect("=");
      sqlServerStatisticsKeywords({"ON", "OFF"});
      if (eat("ON")) option.value = true;
      else {
        expect("OFF");
        option.value = false;
      }
      break;
    case Option::MaxDop:
      expect("=");
      option.value = ddlUnsignedInteger();
      break;
    default:
      break;
    }
    option.origin = {start, previous().range.end};
    options.push_back(std::move(option));
  } while (eat(","));
}

void validateSqlServerStatisticsOptions(Compilation &compilation,
                                       const std::vector<SqlServerStatisticsOption> &options,
                                       bool create, bool filtered) {
  std::array<bool, statisticsOptions.size()> seen{};
  bool sampleChosen = false, scopeChosen = false;
  for (const auto &option : options) {
    checkStop(compilation);
    const auto error = [&](const char *message) {
      compilation.report(DiagnosticCode::InvalidQueryShape, option.origin, message);
    };
    const auto kind = option.kind;
    auto &repeated = seen.at(static_cast<std::size_t>(kind));
    if (repeated) {
      error("statistics option appears more than once");
      continue;
    }
    repeated = true;
    if (sampleMode(kind)) {
      if (sampleChosen) error("statistics statement accepts one sampling mode");
      sampleChosen = true;
    }
    if (statisticsScope(kind)) {
      if (scopeChosen) error("UPDATE STATISTICS accepts one of ALL, COLUMNS, or INDEX");
      scopeChosen = true;
    }
    if (create && filtered && kind == Option::Incremental && std::get<bool>(option.value))
      error("filtered statistics cannot use INCREMENTAL = ON");
    if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
      if (sample->percent && sample->size > 100) error("statistics sample percentage must be between 0 and 100");
    } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
      constexpr std::uint64_t maximum = 2147483647;
      for (const auto &[first, last] : *partitions) {
        checkStop(compilation);
        if (!first || first > maximum || (last && (*last < first || *last > maximum))) {
          error("statistics partition ranges require increasing positive integer positions");
          break;
        }
      }
    } else if (kind == Option::MaxDop && std::get<std::uint64_t>(option.value) > 64) {
      error("statistics MAXDOP must be between 0 and 64");
    }
  }
}
} // namespace navidog::sql::compiler
