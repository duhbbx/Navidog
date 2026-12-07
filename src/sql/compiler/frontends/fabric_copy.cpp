#include "frontends.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Option = FabricCopyOptionKind;
using Format = FabricCopyFormat;
using Authentication = FabricCopyAuthentication;
using Location = FabricCopySourceKind;

enum class Argument { Format, Credential, Location, Integer, Text, Boolean };
struct CopyOptionSpec {
  Option kind;
  const char *name;
  Argument argument;
  unsigned formats;
};

constexpr unsigned csv = 1u << static_cast<unsigned>(Format::Csv);
constexpr unsigned json = 1u << static_cast<unsigned>(Format::JsonLines);
constexpr unsigned parquet = 1u << static_cast<unsigned>(Format::Parquet);
constexpr unsigned all = csv | json | parquet;
constexpr auto options = std::array{
    CopyOptionSpec{Option::FileType, "FILE_TYPE", Argument::Format, all},
    CopyOptionSpec{Option::Credential, "CREDENTIAL", Argument::Credential, all},
    CopyOptionSpec{Option::ErrorFile, "ERRORFILE", Argument::Location, csv | json},
    CopyOptionSpec{Option::ErrorFileCredential, "ERRORFILE_CREDENTIAL", Argument::Credential, csv | json},
    CopyOptionSpec{Option::MaxErrors, "MAXERRORS", Argument::Integer, csv | json},
    CopyOptionSpec{Option::Compression, "COMPRESSION", Argument::Text, csv | parquet},
    CopyOptionSpec{Option::FieldQuote, "FIELDQUOTE", Argument::Text, csv},
    CopyOptionSpec{Option::FieldTerminator, "FIELDTERMINATOR", Argument::Text, csv},
    CopyOptionSpec{Option::RowTerminator, "ROWTERMINATOR", Argument::Text, csv},
    CopyOptionSpec{Option::FirstRow, "FIRSTROW", Argument::Integer, csv},
    CopyOptionSpec{Option::DateFormat, "DATEFORMAT", Argument::Text, csv | json},
    CopyOptionSpec{Option::Encoding, "ENCODING", Argument::Text, csv | json},
    CopyOptionSpec{Option::ParserVersion, "PARSER_VERSION", Argument::Text, csv},
    CopyOptionSpec{Option::MatchColumnCount, "MATCH_COLUMN_COUNT", Argument::Boolean, csv},
    CopyOptionSpec{Option::IdentityInsert, "IDENTITY_INSERT", Argument::Boolean, all},
};

struct SourceContainer {
  Location kind;
  std::string account, container;
  bool operator==(const SourceContainer &other) const {
    return (kind == Location::OneLake) == (other.kind == Location::OneLake) &&
           account == other.account && container == other.container;
  }
};

bool hexadecimal(char character) {
  return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
         (character >= 'A' && character <= 'F');
}

bool uuid(std::string_view name) {
  if (name.size() != 36) return false;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const bool separator = i == 8 || i == 13 || i == 18 || i == 23;
    if (separator ? name[i] != '-' : !hexadecimal(name[i])) return false;
  }
  return true;
}

std::optional<SourceContainer> sourceContainer(std::string_view value) {
  const auto schemaEnd = value.find("://");
  if (schemaEnd == value.npos || asciiUpper(value.substr(0, schemaEnd)) != "HTTPS") return {};
  value.remove_prefix(schemaEnd + 3);
  const auto hostEnd = value.find('/');
  if (hostEnd == value.npos) return {};
  auto host = asciiUpper(value.substr(0, hostEnd));
  auto path = value.substr(hostEnd + 1);
  path = path.substr(0, path.find_first_of("?#"));
  const auto first = path.substr(0, path.find('/'));
  if (first.empty()) return {};
  if (host == "ONELAKE.DFS.FABRIC.MICROSOFT.COM") {
    if (!uuid(first) || path.size() <= first.size()) return {};
    path.remove_prefix(first.size() + 1);
    const auto item = path.substr(0, path.find('/'));
    if (!uuid(item) || path.size() <= item.size() || path.substr(item.size() + 1, 6) != "Files/") return {};
    return SourceContainer{Location::OneLake, asciiUpper(first), asciiUpper(item)};
  }
  constexpr std::string_view blob = ".BLOB.CORE.WINDOWS.NET", lake = ".DFS.CORE.WINDOWS.NET";
  const auto suffix = host.size() > blob.size() && host.compare(host.size() - blob.size(), blob.size(), blob) == 0 ? blob : lake;
  if (host.size() <= suffix.size() || host.compare(host.size() - suffix.size(), suffix.size(), suffix) != 0)
    return {};
  host.resize(host.size() - suffix.size());
  if (host.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != host.npos) return {};
  return SourceContainer{suffix == blob ? Location::AzureBlob : Location::AzureDataLake, std::move(host), std::string(first)};
}

bool oneQuotedCharacter(std::string_view quote) {
  if (quote.size() >= 2 && (quote[0] == '0' && (quote[1] == 'x' || quote[1] == 'X'))) {
    const auto bytes = quote.substr(2);
    return (bytes.size() == 2 || bytes.size() == 4) && std::all_of(bytes.begin(), bytes.end(), hexadecimal);
  }
  return !quote.empty() && std::count_if(quote.begin(), quote.end(), [](unsigned char byte) {
    return (byte & 0xc0) != 0x80;
  }) == 1;
}
} // namespace

const char *fabricCopyOptionName(FabricCopyOptionKind kind) {
  return options[static_cast<std::size_t>(kind)].name;
}

std::optional<Statement> FabricWarehouseParser::dialectStatement() {
  if (!eat("COPY")) return SQLServerParser::dialectStatement();
  const auto begin = previous().range.begin;
  expect("INTO");
  Statement statement;
  statement.kind = StatementKind::Copy;
  auto &target = statement.target.emplace();
  target.name = referencedName(NameCompletionKind::Table);
  target.range = {target.name.front().range.begin, previous().range.end};
  if (target.name.size() > 3) fail("Fabric COPY INTO supports up to three destination name parts");
  auto copy = std::make_shared<BasicFabricCopy<NamePart>>();
  if (eat("(")) {
    do {
      syntaxNode();
      if (copy->columns.size() >= context_.options.limits.columnsPerQuery)
        fail("Fabric COPY column mapping limit exceeded", DiagnosticCode::ResourceLimit);
      noteTableColumn(target.name);
      BasicFabricCopyMapping<NamePart> mapping;
      mapping.target = namePart();
      if (eat("DEFAULT")) {
        mapping.defaultValue = expression();
        requireScalar(mapping.defaultValue);
      }
      if (current().kind == TokenKind::Number) {
        const auto field = ddlUnsignedInteger();
        if (field == 0 || field > std::numeric_limits<int>::max())
          fail("Fabric COPY field ordinals must be positive integers", DiagnosticCode::InvalidQueryShape);
        mapping.sourceField = field;
      } else if (current().kind == TokenKind::String) {
        mapping.sourceField = take().value;
      }
      mapping.origin = {mapping.target.range.begin, previous().range.end};
      copy->columns.push_back(std::move(mapping));
    } while (eat(","));
    expect(")");
  }
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FROM"};
  expect("FROM");
  const auto stringArgument = [&](std::string_view name) {
    if (current().kind != TokenKind::String)
      fail(std::string(name) + " requires a string literal");
    return take();
  };
  std::optional<SourceContainer> firstSource;
  do {
    syntaxNode();
    const auto source = stringArgument("Fabric COPY source");
    auto container = sourceContainer(source.value);
    if (!container)
      fail("Fabric COPY source requires an HTTPS Azure Storage container or a OneLake Files path with workspace and item IDs",
           DiagnosticCode::InvalidQueryShape);
    if (firstSource && !(*container == *firstSource))
      fail("Fabric COPY sources must be in the same storage container or OneLake item", DiagnosticCode::InvalidQueryShape);
    copy->sources.push_back({container->kind, source.range});
    if (!firstSource) firstSource = std::move(container);
  } while (eat(","));

  const auto credential = [&](Option kind) {
    expect("(");
    expect("IDENTITY");
    expect("=");
    const auto identity = asciiUpper(stringArgument("Fabric COPY IDENTITY").value);
    std::optional<Authentication> authentication;
    if (identity == "SHARED ACCESS SIGNATURE") authentication = Authentication::SharedAccessSignature;
    else if (identity == "STORAGE ACCOUNT KEY") authentication = Authentication::StorageAccountKey;
    else if (identity == "WORKSPACE IDENTITY") authentication = Authentication::WorkspaceIdentity;
    if (!authentication || (kind == Option::ErrorFileCredential && *authentication != Authentication::SharedAccessSignature))
      fail("unsupported Fabric COPY credential identity", DiagnosticCode::InvalidQueryShape);
    bool containsSecret = false;
    if (eat(",")) {
      expect("SECRET");
      expect("=");
      containsSecret = !stringArgument("Fabric COPY SECRET").value.empty();
    }
    expect(")");
    if (*authentication != Authentication::WorkspaceIdentity && !containsSecret)
      fail("Fabric COPY credential requires a nonempty SECRET", DiagnosticCode::InvalidQueryShape);
    if (kind == Option::Credential && firstSource->kind == Location::OneLake &&
        *authentication != Authentication::WorkspaceIdentity)
      fail("Fabric COPY from OneLake uses Workspace Identity or the executing identity", DiagnosticCode::InvalidQueryShape);
    return *authentication;
  };

  std::array<bool, options.size()> seen{};
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH"};
  if (eat("WITH")) {
    expect("(");
    do {
      syntaxNode();
      if (completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        choices.clear();
        for (const auto &option : options)
          if (!seen[static_cast<std::size_t>(option.kind)]) choices.push_back(option.name);
      }
      const auto spec = std::find_if(options.begin(), options.end(), [&](const auto &entry) { return at(entry.name); });
      if (spec == options.end()) fail("unsupported Fabric COPY option", DiagnosticCode::UnsupportedSyntax);
      const auto optionBegin = take().range.begin;
      auto &used = seen[static_cast<std::size_t>(spec->kind)];
      if (used) fail(std::string("duplicate Fabric COPY option: ") + spec->name, DiagnosticCode::InvalidQueryShape);
      used = true;
      expect("=");
      FabricCopyOption option{spec->kind, Format::Csv, {}};
      switch (spec->argument) {
      case Argument::Format: {
        const auto value = asciiUpper(stringArgument(spec->name).value);
        if (value == "CSV") copy->format = Format::Csv;
        else if (value == "JSONL") copy->format = Format::JsonLines;
        else if (value == "PARQUET") copy->format = Format::Parquet;
        else fail("Fabric COPY FILE_TYPE must be CSV, JSONL or PARQUET", DiagnosticCode::InvalidQueryShape);
        option.value = copy->format;
        break;
      }
      case Argument::Credential: option.value = credential(spec->kind); break;
      case Argument::Location: {
        const auto location = stringArgument(spec->name);
        if (location.value.empty()) fail("Fabric COPY ERRORFILE requires a nonempty directory");
        option.value = location.range;
        break;
      }
      case Argument::Integer: {
        const auto value = ddlUnsignedInteger();
        if (value > std::numeric_limits<int>::max() || (spec->kind == Option::FirstRow && value == 0))
          fail(std::string("Fabric COPY integer is outside the range for ") + spec->name, DiagnosticCode::InvalidQueryShape);
        option.value = value;
        break;
      }
      case Argument::Boolean: {
        const auto value = asciiUpper(stringArgument(spec->name).value);
        if (value != "ON" && value != "OFF")
          fail(std::string("Fabric COPY ") + spec->name + " requires ON or OFF", DiagnosticCode::InvalidQueryShape);
        option.value = value == "ON";
        break;
      }
      case Argument::Text: {
        auto text = stringArgument(spec->name).value;
        if (spec->kind != Option::FieldQuote && spec->kind != Option::FieldTerminator && spec->kind != Option::RowTerminator)
          text = asciiUpper(text);
        option.value = std::move(text);
        break;
      }
      }
      option.origin = {optionBegin, previous().range.end};
      copy->options.push_back(std::move(option));
    } while (eat(","));
    expect(")");
  }

  const auto report = [&](SourceRange range, std::string message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, range, std::move(message)});
  };
  const auto formatBit = 1u << static_cast<unsigned>(copy->format);
  for (const auto &option : copy->options) {
    const auto &spec = options[static_cast<std::size_t>(option.kind)];
    if (option.kind == Option::ErrorFileCredential && !seen[static_cast<std::size_t>(Option::ErrorFile)])
      report(option.origin, "Fabric COPY ERRORFILE_CREDENTIAL requires ERRORFILE");
    if (!(spec.formats & formatBit)) {
      report(option.origin, std::string("Fabric COPY option is unavailable for this file type: ") + spec.name);
      continue;
    }
    const auto *text = std::get_if<std::string>(&option.value);
    if (!text) continue;
    if (option.kind == Option::Compression && (*text != "GZIP" && *text != "NONE" &&
        !(copy->format == Format::Parquet && *text == "SNAPPY")))
      report(option.origin, "Fabric COPY compression does not match the file type");
    if (option.kind == Option::Encoding && *text != "UTF8" && *text != "UTF16")
      report(option.origin, "Fabric COPY ENCODING must be UTF8 or UTF16");
    if (option.kind == Option::ParserVersion && *text != "1.0" && *text != "2.0")
      report(option.origin, "Fabric COPY PARSER_VERSION must be 1.0 or 2.0");
    if (option.kind == Option::DateFormat && *text != "MDY" && *text != "DMY" && *text != "YMD" &&
        *text != "YDM" && *text != "MYD" && *text != "DYM")
      report(option.origin, "unsupported Fabric COPY DATEFORMAT");
    if (option.kind == Option::FieldQuote && !oneQuotedCharacter(*text))
      report(option.origin, "Fabric COPY FIELDQUOTE requires one character or its hexadecimal encoding");
  }
  for (const auto &column : copy->columns) {
    if (std::holds_alternative<std::uint64_t>(column.sourceField) && copy->format != Format::Csv)
      report(column.origin, "Fabric COPY source field ordinals require FILE_TYPE = 'CSV'");
    if (const auto *path = std::get_if<std::string>(&column.sourceField)) {
      if (copy->format != Format::JsonLines)
        report(column.origin, "Fabric COPY JSON path mappings require FILE_TYPE = 'JSONL'");
      else if (path->empty() || path->front() != '$')
        report(column.origin, "Fabric COPY JSON path must start with '$'");
    }
  }
  statement.fabricCopy = std::move(copy);
  statement.range = {begin, previous().range.end};
  return statement;
}
} // namespace quesail::sql::compiler
