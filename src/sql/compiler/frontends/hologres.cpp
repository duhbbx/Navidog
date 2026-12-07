#include "frontends.hpp"

#include <charconv>
#include <map>
#include <set>

namespace quesail::sql::compiler {
namespace {
using Property = HologresPropertyKind;
using Mode = HologresColumnMode;

constexpr std::pair<std::string_view, Property> propertyNames[]{
    {"ORIENTATION", Property::Orientation},
    {"DISTRIBUTION_KEY", Property::Distribution},
    {"CLUSTERING_KEY", Property::Clustering},
    {"EVENT_TIME_COLUMN", Property::EventTime},
    {"SEGMENT_KEY", Property::EventTime},
    {"BITMAP_COLUMNS", Property::Bitmap},
    {"DICTIONARY_ENCODING_COLUMNS", Property::Dictionary},
    {"TABLE_GROUP", Property::TableGroup},
    {"TIME_TO_LIVE_IN_SECONDS", Property::Ttl},
    {"STORAGE_MODE", Property::StorageMode},
};

bool isColumnList(Property kind) {
  return kind == Property::Distribution || kind == Property::Clustering ||
         kind == Property::EventTime || kind == Property::Bitmap || kind == Property::Dictionary;
}

bool createOnly(Property kind) {
  return kind == Property::Orientation || kind == Property::Distribution ||
         kind == Property::Clustering || kind == Property::EventTime || kind == Property::TableGroup;
}

bool propertySpace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

void skipSpace(std::string_view &text) {
  while (!text.empty() && propertySpace(text.front())) text.remove_prefix(1);
}

bool identifierStart(unsigned char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch >= 128;
}

bool identifierCharacter(unsigned char ch) {
  return identifierStart(ch) || (ch >= '0' && ch <= '9') || ch == '$';
}

std::optional<std::string> propertyColumn(std::string_view &text) {
  if (text.empty()) return {};
  std::string result;
  if (text.front() == '"') {
    text.remove_prefix(1);
    while (!text.empty()) {
      const auto ch = text.front();
      text.remove_prefix(1);
      if (ch != '"') {
        result += ch;
      } else if (!text.empty() && text.front() == '"') {
        result += '"';
        text.remove_prefix(1);
      } else {
        if (result.empty()) return {};
        return result;
      }
    }
    return {};
  }
  if (!identifierStart(static_cast<unsigned char>(text.front()))) return {};
  while (!text.empty() && identifierCharacter(static_cast<unsigned char>(text.front()))) {
    const auto ch = text.front();
    result += ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
    text.remove_prefix(1);
  }
  return result;
}

std::optional<Mode> propertyMode(Property property, std::string_view modifier) {
  const auto name = asciiUpper(modifier);
  if (property == Property::Clustering) {
    if (name == "ASC") return Mode::Ascending;
    if (name == "DESC") return Mode::Descending;
  }
  if (property == Property::Bitmap || property == Property::Dictionary) {
    if (name == "ON") return Mode::On;
    if (name == "OFF") return Mode::Off;
    if (name == "AUTO" && property == Property::Dictionary) return Mode::Auto;
  }
  return {};
}

bool unsupportedKeyType(const SqlType &type, Property kind) {
  using F = TypeFamily;
  if (type.arrayDimensions || type.structured ||
      type.family == F::Floating || type.family == F::Numeric || type.family == F::Decimal)
    return true;
  if (!type.opaqueName.empty()) {
    const auto name = asciiUpper(type.opaqueName.back());
    if (name == "JSON" || name == "JSONB") return true;
    if (kind != Property::Distribution && (name == "BIT" || name == "VARBIT" || name == "MONEY"))
      return true;
  }
  return kind == Property::Clustering && type.family == F::Time && type.timeZone == TimeZoneKind::With;
}
} // namespace

bool HologresParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("WITH") || !at("(", 1)) return false;
  tableProperties(ddl, take().range);
  return true;
}

bool HologresParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("SET") || !at("(", 1)) return false;
  tableProperties(ddl, take().range);
  return true;
}

void HologresParser::tableProperties(DdlSyntax &ddl, SourceRange keyword) {
  if (ddl.hologresProperties) fail("duplicate Hologres table property clause");
  auto properties = std::make_shared<std::vector<HologresProperty>>();
  std::set<std::string, std::less<>> names;
  std::set<Property> known;
  expect("(");
  if (!at(")")) do {
    syntaxNode();
    HologresProperty property;
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
      fail("expected a Hologres table property");
    const auto name = take();
    property.name = name.value;
    const auto upper = asciiUpper(name.value);
    for (const auto &[label, kind] : propertyNames)
      if (upper == label) {
        property.kind = kind;
        break;
      }
    if (!names.insert(upper).second ||
        (property.kind != Property::Other && !known.insert(property.kind).second))
      fail("duplicate Hologres table property: " + name.value);
    expect("=");
    if (current().kind != TokenKind::String &&
        (property.kind != Property::Other ||
         (current().kind != TokenKind::Number && current().kind != TokenKind::Word &&
          current().kind != TokenKind::Identifier)))
      fail("expected a Hologres table property value");
    const auto value = take();
    property.value = value.value;
    property.origin = {name.range.begin, value.range.end};
    property.valueOrigin = value.range;
    if (isColumnList(property.kind)) {
      std::string_view list(property.value);
      skipSpace(list);
      if (list.empty() && property.kind == Property::Distribution)
        context_.report(DiagnosticCode::InvalidQueryShape, value.range, "Hologres distribution key cannot be empty");
      while (!list.empty()) {
        syntaxNode();
        if (property.columns.size() >= context_.options.limits.columnsPerQuery)
          fail("Hologres table property column limit exceeded", DiagnosticCode::ResourceLimit);
        auto column = propertyColumn(list);
        if (!column) {
          context_.report(DiagnosticCode::ExpectedToken, value.range, "expected a column in Hologres table property");
          break;
        }
        skipSpace(list);
        Mode mode = Mode::Default;
        if (!list.empty() && list.front() == ':') {
          list.remove_prefix(1);
          skipSpace(list);
          const auto modifier = propertyColumn(list);
          const auto parsed = modifier ? propertyMode(property.kind, *modifier) : std::nullopt;
          if (!parsed)
            context_.report(DiagnosticCode::InvalidQueryShape, value.range, "invalid modifier for Hologres table property");
          else
            mode = *parsed;
          skipSpace(list);
        }
        property.columns.push_back({std::move(*column), mode});
        if (list.empty()) break;
        if (list.front() == ',') list.remove_prefix(1);
        else {
          context_.report(DiagnosticCode::ExpectedToken, value.range, "expected ',' between Hologres property columns");
          break;
        }
        skipSpace(list);
        if (list.empty())
          context_.report(DiagnosticCode::ExpectedToken, value.range, "expected a column after ',' in Hologres table property");
      }
    } else if (property.kind == Property::Orientation) {
      const auto mode = asciiUpper(value.value);
      if (mode == "ROW") property.orientation = HologresOrientation::Row;
      else if (mode == "COLUMN") property.orientation = HologresOrientation::Column;
      else if (mode == "ROW,COLUMN") property.orientation = HologresOrientation::Hybrid;
      else context_.report(DiagnosticCode::InvalidQueryShape, value.range, "invalid Hologres table orientation");
    } else if (property.kind == Property::Ttl) {
      std::uint64_t seconds = 0;
      const auto end = value.value.data() + value.value.size();
      const auto converted = std::from_chars(value.value.data(), end, seconds);
      if (converted.ec != std::errc{} || converted.ptr != end || seconds < 86400)
        context_.report(DiagnosticCode::InvalidQueryShape, value.range, "Hologres table TTL must be at least 86400 seconds");
      else property.ttlSeconds = seconds;
    } else if (property.kind == Property::StorageMode) {
      const auto mode = asciiUpper(value.value);
      if (mode != "HOT" && mode != "COLD")
        context_.report(DiagnosticCode::InvalidQueryShape, value.range, "Hologres storage mode must be hot or cold");
    }
    properties->push_back(std::move(property));
  } while (eat(","));
  expect(")");
  if (!known.empty()) {
    const auto &version = context_.options.nativeProductVersion;
    if (version && !version->couldMeet(2, 1))
      context_.report(DiagnosticCode::UnsupportedVersion, {keyword.begin, previous().range.end},
                      "Hologres inline table properties require V2.1 or later");
  }
  ddl.hologresProperties = std::move(properties);
}

void validateHologresDdl(Compilation &c, const ModelStatement &query, const TableDefinition *table) {
  const auto &ddl = *query.ddl;
  if (ddl.object != ObjectKind::Table || !ddl.hologresProperties) return;
  const bool creating = query.kind == StatementKind::Create;
  const bool columnsComplete = creating ? !query.source && ddl.likeTable.empty() && !ddl.postgresPartitionLink
                                        : table && table->complete;
  std::map<std::string, SqlType, std::less<>> columns;
  std::set<std::string, std::less<>> primary;
  if (creating) {
    const auto collectPrimary = [&](const auto &constraint) {
      if (constraint.kind == ConstraintKind::PrimaryKey)
        primary.insert(constraint.columns.begin(), constraint.columns.end());
    };
    for (const auto &constraint : ddl.constraints) collectPrimary(constraint);
    for (const auto &column : ddl.definitions) {
      for (const auto &constraint : column.constraints) collectPrimary(constraint);
      columns.emplace(column.name, resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration).type);
    }
  } else if (table) {
    for (const auto &column : table->columns) columns.emplace(column.name, column.sqlType ? *column.sqlType : SqlType{});
  }
  std::optional<HologresOrientation> orientation;
  for (const auto &property : *ddl.hologresProperties) {
    if (!property.orientation) continue;
    orientation = property.orientation;
    if (creating && columnsComplete && primary.empty() && *orientation != HologresOrientation::Column)
      c.report(DiagnosticCode::InvalidQueryShape, property.valueOrigin, "Hologres row or hybrid storage requires a primary key");
  }
  for (const auto &property : *ddl.hologresProperties) {
    checkStop(c);
    if (!creating && createOnly(property.kind))
      c.report(DiagnosticCode::InvalidQueryShape, property.origin, "Hologres table property can only be set during creation");
    if (orientation == HologresOrientation::Row &&
        (property.kind == Property::EventTime || property.kind == Property::Bitmap || property.kind == Property::Dictionary))
      c.report(DiagnosticCode::InvalidQueryShape, property.origin, "Hologres table property requires column storage");
    std::set<std::string_view> used;
    for (const auto &column : property.columns) {
      checkStop(c);
      if (!used.insert(column.name).second)
        c.report(DiagnosticCode::DuplicateAlias, property.valueOrigin, "duplicate Hologres property column: " + column.name);
      const auto found = columns.find(column.name);
      if (found == columns.end()) {
        if (columnsComplete)
          c.report(DiagnosticCode::UnknownColumn, property.valueOrigin, "unknown Hologres property column: " + column.name);
        continue;
      }
      if (property.kind == Property::Distribution && !primary.empty() && !primary.count(column.name))
        c.report(DiagnosticCode::InvalidQueryShape, property.valueOrigin, "Hologres distribution key must be a subset of the primary key");
      if ((property.kind == Property::Distribution || property.kind == Property::Clustering ||
           property.kind == Property::EventTime) && unsupportedKeyType(found->second, property.kind))
        c.report(DiagnosticCode::InvalidQueryShape, property.valueOrigin, "unsupported type for Hologres key column: " + column.name);
    }
  }
}

} // namespace quesail::sql::compiler
