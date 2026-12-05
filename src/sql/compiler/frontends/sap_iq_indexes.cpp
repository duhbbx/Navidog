#include "frontends.hpp"
#include <algorithm>
#include <array>
#include <set>
#include <tuple>

namespace navidog::sql::compiler {
namespace {
using IndexKind = SapIqIndexKind;
constexpr std::array<std::pair<std::string_view, IndexKind>, 9> indexKinds{{
    {"CMP", IndexKind::Compare}, {"DATE", IndexKind::Date}, {"DTTM", IndexKind::DateTime},
    {"HG", IndexKind::HighGroup}, {"HNG", IndexKind::HighNonGroup}, {"LF", IndexKind::LowFast},
    {"TEXT", IndexKind::Text}, {"TIME", IndexKind::Time}, {"WD", IndexKind::Word},
}};

bool sameColumnType(const SqlType &left, const SqlType &right) {
  return std::tie(left.family, left.bits, left.precision, left.scale, left.length, left.lengthUnit,
                  left.unsignedInteger, left.flavor) ==
         std::tie(right.family, right.bits, right.precision, right.scale, right.length, right.lengthUnit,
                  right.unsignedInteger, right.flavor);
}
} // namespace

std::string_view sapIqIndexKindName(SapIqIndexKind kind) {
  const auto item = std::find_if(indexKinds.begin(), indexKinds.end(), [kind](const auto &entry) {
    return entry.second == kind;
  });
  return item == indexKinds.end() ? std::string_view{} : item->first;
}

void SapIqParser::tableStorePrefix(DdlSyntax &ddl) {
  if (at("INDEX", 1) && current().kind == TokenKind::Word) {
    const auto spelling = asciiUpper(current().value);
    for (const auto &[name, kind] : indexKinds)
      if (spelling == name) {
        const auto &version = context_.options.nativeProductVersion;
        if (kind == IndexKind::LowFast && version && version->major >= 16 &&
            (version->major > 16 || (version->minor && *version->minor > 0)))
          fail("SAP IQ LF indexes are legacy indexes in this release", DiagnosticCode::UnsupportedVersion);
        ddl.sapIqIndex = SapIqIndex{};
        ddl.sapIqIndex->kind = kind;
        ddl.sapIqIndex->explicitKind = true;
        ddl.sapIqIndex->origin = take().range;
        return;
      }
  }
  SqlAnywhereParser::tableStorePrefix(ddl);
}

bool SapIqParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return SqlAnywhereParser::createDialectDdl(statement, ddl);
  if (ddl.name.size() != 1 || ddl.temporary || ddl.orReplace)
    fail("SAP IQ CREATE INDEX requires an unqualified name without temporary or replacement modifiers");
  if (!ddl.sapIqIndex) {
    ddl.sapIqIndex.emplace();
    ddl.sapIqIndex->origin.begin = ddl.name.front().range.begin;
  }
  auto &index = *ddl.sapIqIndex;
  expect("ON");
  ddl.indexedTable = referencedName(NameCompletionKind::Table);
  if (ddl.indexedTable.size() > 2) fail("SAP IQ index target accepts at most one owner qualifier");
  expect("(");
  do {
    if (ddl.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("SAP IQ index key count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    noteTableColumn(ddl.indexedTable);
    auto column = qualifiedName();
    if (column.size() > 2) fail("SAP IQ index column allows at most one relation qualifier");
    Expr expression;
    expression.kind = ExprKind::Name;
    expression.range = {column.front().range.begin, column.back().range.end};
    expression.name = std::move(column);
    decltype(ddl.keys)::value_type key;
    key.expression = node(std::move(expression));
    ddl.keys.push_back(std::move(key));
  } while (eat(","));
  expect(")");
  if (ddl.unique && index.kind != IndexKind::HighGroup)
    fail("SAP IQ UNIQUE is allowed only on HG indexes", DiagnosticCode::InvalidQueryShape);
  if (index.kind == IndexKind::Compare && ddl.keys.size() != 2)
    fail("SAP IQ CMP indexes require two columns", DiagnosticCode::InvalidQueryShape);
  if (ddl.keys.size() > 1 && index.kind != IndexKind::Compare && index.kind != IndexKind::HighGroup)
    fail("SAP IQ allows multiple index keys only for HG and CMP", DiagnosticCode::InvalidQueryShape);
  if (eat("IN") || eat("ON")) {
    const auto space = namePart();
    ddl.tablespace = context_.ast.identifier(space.identifier);
  }
  if (eat("NOTIFY")) index.notifyRows = ddlUnsignedInteger();
  while (at("DELIMITED") || at("LIMIT")) {
    if (index.kind != IndexKind::Word)
      fail("SAP IQ DELIMITED BY and LIMIT are WD index options", DiagnosticCode::InvalidQueryShape);
    if (eat("DELIMITED")) {
      expect("BY");
      if (current().kind != TokenKind::String) fail("SAP IQ WD delimiters require a string literal");
      const auto separators = take();
      const auto characters = std::count_if(separators.value.begin(), separators.value.end(), [](unsigned char ch) {
        return (ch & 0xc0) != 0x80;
      });
      if (characters > 256) fail("SAP IQ WD indexes allow at most 256 separator characters", DiagnosticCode::InvalidQueryShape);
      index.delimiters = separators.value;
    } else {
      expect("LIMIT");
      const auto value = ddlUnsignedInteger();
      if (!value || value > 255) fail("SAP IQ WD word length must be between 1 and 255 bytes", DiagnosticCode::InvalidQueryShape);
      index.wordLimit = static_cast<std::uint16_t>(value);
    }
  }
  index.origin.end = previous().range.end;
  return true;
}

void validateSapIqIndex(Compilation &c, const ModelStatement &query) {
  if (!query.ddl || !query.ddl->sapIqIndex) return;
  const auto &ddl = *query.ddl;
  const auto &index = *ddl.sapIqIndex;
  const auto report = [&c](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const auto *definition = query.tables.empty() ? nullptr : query.tables.front().definition.get();
  if (definition && definition->kind == ObjectKind::View) {
    report(index.origin, "SAP IQ indexes require a table target");
    return;
  }
  if (definition && ((definition->sqlAnywhereTemporaryTable && asciiUpper(ddl.tablespace) == "IQ_SYSTEM_MAIN") ||
                     (!definition->sqlAnywhereTemporaryTable && asciiUpper(ddl.tablespace) == "IQ_SYSTEM_TEMP")))
    report(index.origin, "SAP IQ index dbspace must use the same store class as its table");
  std::set<std::string> namedKeys;
  std::set<std::size_t> boundKeys;
  const SqlType *compareType = nullptr;
  std::size_t wideKeys = 0;
  for (const auto &key : ddl.keys) {
    checkStop(c);
    const auto &value = query.expressions.at(key.expression);
    const bool bound = definition && value.binding && value.binding->scope == query.id &&
        value.binding->column < definition->columns.size();
    const auto inserted = bound ? boundKeys.insert(value.binding->column).second
                                : namedKeys.insert(value.name.back()).second;
    if (!inserted) report(value.origin, "SAP IQ indexes require distinct column keys");
    if (!bound) continue;
    const auto &column = definition->columns[value.binding->column];
    const auto *type = column.sqlType.get();
    if (!type || type->family == TypeFamily::Unknown) continue;
    const auto family = type->family;
    const bool character = family == TypeFamily::Character || family == TypeFamily::VarCharacter || family == TypeFamily::String;
    const bool binary = family == TypeFamily::Binary || family == TypeFamily::VarBinary || family == TypeFamily::Bytes;
    if (family == TypeFamily::Boolean ||
        (index.kind == IndexKind::Date && family != TypeFamily::Date) ||
        (index.kind == IndexKind::Time && family != TypeFamily::Time) ||
        (index.kind == IndexKind::DateTime && family != TypeFamily::Timestamp) ||
        (index.kind == IndexKind::Word && !character) ||
        (index.kind == IndexKind::Text && !character && !binary))
      report(value.origin, "column type is incompatible with the SAP IQ index method");
    if (index.kind == IndexKind::Compare) {
      if (compareType && !sameColumnType(*type, *compareType))
        report(value.origin, "SAP IQ CMP index columns require the same type and facets");
      compareType = type;
    }
    if (index.kind == IndexKind::HighGroup && (character || binary) && type->length && *type->length > 255) {
      const auto maxWidth = ddl.keys.size() == 1 ? 5300 : 5297;
      if (++wideKeys > 1 || *type->length > static_cast<std::uint64_t>(maxWidth))
        report(value.origin, "SAP IQ HG index exceeds the maximum width for a character or binary key");
    }
  }
}

} // namespace navidog::sql::compiler
