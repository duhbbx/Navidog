#include "frontends/frontends.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace navidog::sql::compiler {
namespace {
using Option = SqlServerBulkOptionKind;
using Format = SqlServerBulkFormat;
using Source = SqlServerBulkSource;
enum class Argument { Location, Text, Integer, Flag, Format, Order };
enum class FabricSupport { Available, Ignored, Unsupported };
struct OptionSpec {
  const char *name;
  Argument argument;
  FabricSupport fabric;
  int firstSqlServerVersion;

  constexpr OptionSpec(const char *name, Argument argument,
                       FabricSupport fabric = FabricSupport::Available, int firstSqlServerVersion = 0)
      : name(name), argument(argument), fabric(fabric), firstSqlServerVersion(firstSqlServerVersion) {}
};
constexpr auto options = std::array{
    OptionSpec{"DATA_SOURCE", Argument::Text, FabricSupport::Available, 14},
    OptionSpec{"CODEPAGE", Argument::Text},
    OptionSpec{"DATAFILETYPE", Argument::Text},
    OptionSpec{"ROWTERMINATOR", Argument::Text},
    OptionSpec{"FIELDTERMINATOR", Argument::Text},
    OptionSpec{"FORMAT", Argument::Format, FabricSupport::Available, 14},
    OptionSpec{"FIELDQUOTE", Argument::Text, FabricSupport::Available, 14},
    OptionSpec{"FIRSTROW", Argument::Integer},
    OptionSpec{"LASTROW", Argument::Integer},
    OptionSpec{"FORMATFILE", Argument::Location},
    OptionSpec{"FORMATFILE_DATA_SOURCE", Argument::Text, FabricSupport::Available, 14},
    OptionSpec{"MAXERRORS", Argument::Integer},
    OptionSpec{"ERRORFILE", Argument::Location},
    OptionSpec{"ERRORFILE_DATA_SOURCE", Argument::Text, FabricSupport::Available, 14},
    OptionSpec{"KEEPIDENTITY", Argument::Flag, FabricSupport::Unsupported},
    OptionSpec{"KEEPNULLS", Argument::Flag, FabricSupport::Unsupported},
    OptionSpec{"FIRE_TRIGGERS", Argument::Flag, FabricSupport::Ignored},
    OptionSpec{"CHECK_CONSTRAINTS", Argument::Flag, FabricSupport::Ignored},
    OptionSpec{"TABLOCK", Argument::Flag, FabricSupport::Ignored},
    OptionSpec{"ORDER", Argument::Order, FabricSupport::Ignored},
    OptionSpec{"ROWS_PER_BATCH", Argument::Integer, FabricSupport::Ignored},
    OptionSpec{"KILOBYTES_PER_BATCH", Argument::Integer, FabricSupport::Ignored},
    OptionSpec{"BATCHSIZE", Argument::Integer, FabricSupport::Ignored},
};
static_assert(options.size() == static_cast<std::size_t>(Option::BatchSize) + 1);

bool asciiDigit(char value) { return value >= '0' && value <= '9'; }
bool windowsPath(std::string_view path) {
  const auto drive = !path.empty() && ((path[0] >= 'a' && path[0] <= 'z') ||
                                      (path[0] >= 'A' && path[0] <= 'Z'));
  return (drive && path.size() > 1 && path[1] == ':') || path.substr(0, 2) == "\\\\" || path.substr(0, 2) == "//";
}
std::string uriScheme(std::string_view path) {
  const auto delimiter = path.find("://");
  return delimiter == path.npos ? std::string{} : asciiUpper(path.substr(0, delimiter));
}
} // namespace

const char *sqlServerBulkOptionName(SqlServerBulkOptionKind kind) {
  return options[static_cast<std::size_t>(kind)].name;
}

std::optional<Statement> SQLServerParser::dialectStatement() {
  if (!at("BULK") || !at("INSERT", 1)) return {};
  const auto profile = context_.options.extension;
  const bool fabric = profile == SqlExtension::FabricWarehouse;
  if (!fabric && profile != SqlExtension::None)
    fail("BULK INSERT is unavailable in this T-SQL profile", DiagnosticCode::UnsupportedSyntax);
  const auto begin = take().range.begin;
  expect("INSERT");
  Statement statement;
  statement.kind = StatementKind::Copy;
  auto &target = statement.target.emplace();
  target.name = referencedName(NameCompletionKind::Table);
  target.range = {target.name.front().range.begin, previous().range.end};
  if (target.name.size() > 3) fail("BULK INSERT supports up to three destination name parts");
  expect("FROM");
  const auto stringValue = [&](std::string_view option) {
    if (current().kind != TokenKind::String)
      fail("BULK INSERT " + std::string(option) + " requires a string literal");
    return take();
  };
  const auto location = stringValue("FROM");
  if (location.value.empty()) fail("BULK INSERT requires a source path");
  auto bulk = std::make_shared<BasicSqlServerBulkInsert<NamePart>>();
  bulk->sourceLocation = location.range;
  std::array<bool, options.size()> seen{};
  const auto has = [&](Option option) { return seen[static_cast<std::size_t>(option)]; };
  std::optional<std::uint64_t> firstRow, lastRow;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH"};
  if (eat("WITH")) {
    expect("(");
    do {
      syntaxNode();
      if (completionNameAhead()) {
        auto &keywords = nameCompletionProbe_->keywords;
        keywords.clear();
        for (std::size_t i = 0; i < options.size(); ++i) {
          const auto &option = options[i];
          if (!seen[i] && (fabric ? option.fabric != FabricSupport::Unsupported :
              context_.options.sqlServerAtLeast(option.firstSqlServerVersion))) keywords.push_back(option.name);
        }
      }
      const auto spec = std::find_if(options.begin(), options.end(), [&](const auto &entry) { return at(entry.name); });
      if (spec == options.end()) fail("unknown BULK INSERT option");
      const auto index = static_cast<std::size_t>(spec - options.begin());
      const auto kind = static_cast<Option>(index);
      const std::string name = spec->name;
      if (seen[index]) fail("duplicate BULK INSERT option: " + name);
      if (fabric && spec->fabric == FabricSupport::Unsupported)
        fail("Fabric Warehouse BULK INSERT does not support " + name, DiagnosticCode::UnsupportedSyntax);
      if (!fabric && !context_.options.sqlServerAtLeast(spec->firstSqlServerVersion))
        fail("BULK INSERT " + name + " requires SQL Server 2017 or later", DiagnosticCode::UnsupportedVersion);
      seen[index] = true;
      BasicSqlServerBulkOption<NamePart> option{kind, true, fabric && spec->fabric == FabricSupport::Ignored,
                                               {take().range.begin, 0}};
      if (spec->argument != Argument::Flag && spec->argument != Argument::Order) expect("=");
      switch (spec->argument) {
      case Argument::Location: {
        const auto path = stringValue(name);
        if (path.value.empty()) fail("BULK INSERT " + name + " requires a nonempty path");
        if (fabric && windowsPath(path.value))
          fail("Fabric Warehouse BULK INSERT cannot use a server file path", DiagnosticCode::InvalidQueryShape);
        option.value = path.range;
        break;
      }
      case Argument::Text: {
        const auto token = stringValue(name);
        const auto value = asciiUpper(token.value);
        if (kind == Option::DataFileType && value != "CHAR" && value != "WIDECHAR" &&
            (fabric || (value != "NATIVE" && value != "WIDENATIVE")))
          fail("invalid BULK INSERT DATAFILETYPE for this platform", DiagnosticCode::InvalidQueryShape);
        if (kind == Option::CodePage) {
          const bool number = !value.empty() && std::all_of(value.begin(), value.end(), asciiDigit);
          if (!number && value != "ACP" && (fabric || (value != "OEM" && value != "RAW")))
            fail("invalid BULK INSERT CODEPAGE for this platform", DiagnosticCode::InvalidQueryShape);
          if (!fabric && value == "65001" && !context_.options.sqlServerAtLeast(13))
            fail("UTF-8 BULK INSERT requires SQL Server 2016 or later", DiagnosticCode::UnsupportedVersion);
        }
        if (kind == Option::FieldQuote && (token.value.empty() ||
            std::count_if(token.value.begin(), token.value.end(), [](unsigned char byte) {
              return (byte & 0xc0) != 0x80;
            }) != 1))
          fail("BULK INSERT FIELDQUOTE requires one character", DiagnosticCode::InvalidQueryShape);
        if ((kind == Option::DataSource || kind == Option::FormatFileDataSource ||
             kind == Option::ErrorFileDataSource) && token.value.empty())
          fail("BULK INSERT " + name + " requires an external data source name");
        option.value = token.value;
        break;
      }
      case Argument::Integer: {
        const auto value = ddlUnsignedInteger();
        if (value > std::numeric_limits<int>::max() || (!value &&
            (kind == Option::FirstRow || kind == Option::LastRow || kind == Option::RowsPerBatch ||
             kind == Option::KilobytesPerBatch)))
          fail("integer outside the range for BULK INSERT " + name, DiagnosticCode::InvalidQueryShape);
        if (kind == Option::FirstRow) firstRow = value;
        if (kind == Option::LastRow) lastRow = value;
        option.value = value;
        break;
      }
      case Argument::Flag: break;
      case Argument::Format: {
        const auto type = asciiUpper(stringValue(name).value);
        if (type == "CSV") bulk->format = Format::Csv;
        else if (type == "PARQUET" && fabric) bulk->format = Format::Parquet;
        else fail("invalid BULK INSERT FORMAT for this platform", DiagnosticCode::InvalidQueryShape);
        option.value = bulk->format;
        break;
      }
      case Argument::Order: {
        std::vector<BasicSqlServerBulkOrder<NamePart>> columns;
        expect("(");
        do {
          if (columns.size() >= context_.options.limits.columnsPerQuery)
            fail("BULK INSERT ORDER exceeds the column limit", DiagnosticCode::ResourceLimit);
          auto column = namePart();
          const bool descending = eat("DESC");
          if (!descending) eat("ASC");
          columns.push_back({column, descending, {column.range.begin, previous().range.end}});
        } while (eat(","));
        expect(")");
        option.value = std::move(columns);
        break;
      }
      }
      option.origin.end = previous().range.end;
      bulk->options.push_back(std::move(option));
    } while (eat(","));
    expect(")");
  }
  const auto scheme = uriScheme(location.value);
  if (has(Option::DataSource)) {
    if (!scheme.empty() || windowsPath(location.value))
      fail("BULK INSERT FROM must be relative to DATA_SOURCE", DiagnosticCode::InvalidQueryShape);
    bulk->sourceKind = Source::ExternalDataSource;
  } else if (!scheme.empty() && !windowsPath(location.value)) {
    if (scheme != "HTTPS" && (!fabric || scheme != "ABFSS"))
      fail("unsupported storage URI scheme for BULK INSERT", DiagnosticCode::InvalidQueryShape);
    bulk->sourceKind = Source::StorageUri;
  } else if (fabric) {
    fail("Fabric Warehouse BULK INSERT requires a storage URI or DATA_SOURCE", DiagnosticCode::InvalidQueryShape);
  }
  if (!fabric && location.value.find('*') != std::string::npos)
    fail("SQL Server BULK INSERT does not support wildcards", DiagnosticCode::UnsupportedSyntax);
  if (has(Option::FormatFileDataSource) && !has(Option::FormatFile))
    fail("BULK INSERT FORMATFILE_DATA_SOURCE requires FORMATFILE", DiagnosticCode::InvalidQueryShape);
  if (has(Option::ErrorFileDataSource) && !has(Option::ErrorFile))
    fail("BULK INSERT ERRORFILE_DATA_SOURCE requires ERRORFILE", DiagnosticCode::InvalidQueryShape);
  if (firstRow && lastRow && *lastRow < *firstRow)
    fail("BULK INSERT LASTROW precedes FIRSTROW", DiagnosticCode::InvalidQueryShape);
  statement.range = {begin, previous().range.end};
  statement.sqlServerBulkInsert = std::move(bulk);
  return statement;
}
} // namespace navidog::sql::compiler
