#include "db2i.hpp"
#include "frontends/frontends.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace quesail::sql::compiler {

Statement Db2iParser::labelStatement() {
  auto label = std::make_shared<Db2iLabelSyntax>();
  label->origin.begin = current().range.begin;
  expect("LABEL");
  expect("ON");
  const auto text = [&](BasicDb2iLabelEntry<NamePart> &entry, bool column) {
    entry.style = column ? (eat("TEXT") ? Db2iLabelStyle::ColumnText : Db2iLabelStyle::ColumnHeading)
                         : Db2iLabelStyle::ObjectText;
    expect("IS");
    if (current().kind != TokenKind::String) fail("Db2 for i LABEL requires a character string literal");
    auto literal = take();
    entry.text = std::move(literal.value);
    entry.textOrigin = literal.range;
  };
  if (eat("TABLE")) {
    label->table = referencedName(NameCompletionKind::Relation);
    text(label->entries.emplace_back(), false);
  } else if (eat("COLUMN")) {
    label->table = referencedName(NameCompletionKind::Relation);
    if (label->table.size() < 2) fail("LABEL ON COLUMN requires a table-qualified column name");
    auto &entry = label->entries.emplace_back();
    entry.column = label->table.back();
    entry.columnOrigin = label->table.back().range;
    label->table.pop_back();
    text(entry, true);
  } else {
    label->table = referencedName(NameCompletionKind::Relation);
    expect("(");
    do {
      syntaxNode();
      auto &entry = label->entries.emplace_back();
      entry.column = namePart();
      entry.columnOrigin = entry.column->range;
      text(entry, true);
    } while (eat(","));
    expect(")");
  }
  if (label->table.size() > 3) fail("Db2 for i LABEL table names accept at most server.library.table");
  if (current().kind != TokenKind::End && !at(";")) fail("unexpected clause in Db2 for i LABEL");
  label->origin.end = previous().range.end;
  label->tableOrigin = {label->table.front().range.begin, label->table.back().range.end};
  Statement statement;
  statement.kind = StatementKind::Comment;
  statement.db2iLabel = std::move(label);
  return statement;
}

std::shared_ptr<const ModelDb2iLabel> lowerDb2iLabel(Compilation &c, const Db2iLabelSyntax &syntax,
    const NameResolutionContext &names, const CatalogSnapshot *catalog) {
  auto label = std::make_shared<ModelDb2iLabel>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted);
  };
  label->origin = syntax.origin;
  label->tableOrigin = syntax.tableOrigin;
  for (const auto &part : syntax.table) label->table.push_back(name(part));

  std::optional<TableDefinition> table;
  if (catalog) {
    table = catalog->findTable(names, label->table);
    if (!table && catalog->tableLookupComplete(names, label->table))
      c.report(DiagnosticCode::UnknownTable, label->tableOrigin, "Db2 for i LABEL target table or view was not found");
    else if (table && table->sessionTemporary)
      c.report(DiagnosticCode::InvalidQueryShape, label->tableOrigin,
               "Db2 for i LABEL cannot target a declared temporary table");
  }
  std::unordered_map<std::string_view, std::string_view> columnNames;
  if (table) {
    columnNames.reserve(table->columns.size());
    for (const auto &column : table->columns) {
      columnNames.emplace(column.name, column.name);
      if (column.db2iSystemColumn) columnNames.emplace(column.db2iSystemColumn->name, column.name);
    }
  }
  std::set<std::pair<std::string, Db2iLabelStyle>> used;
  for (const auto &spec : syntax.entries) {
    checkStop(c);
    auto &entry = label->entries.emplace_back();
    entry.style = spec.style;
    entry.columnOrigin = spec.columnOrigin;
    entry.textOrigin = spec.textOrigin;
    entry.text = spec.text;
    const auto maxBytes = entry.style == Db2iLabelStyle::ColumnHeading ? 60 : 50;
    const auto characters = std::count_if(entry.text.begin(), entry.text.end(), [](unsigned char ch) {
      return (ch & 0xc0) != 0x80;
    });
    if (characters > maxBytes)
      c.report(DiagnosticCode::InvalidQueryShape, entry.textOrigin,
               "Db2 for i label exceeds the " + std::to_string(maxBytes) + "-byte limit");
    if (!spec.column) continue;
    entry.column = name(*spec.column);
    if (table) {
      const auto field = columnNames.find(*entry.column);
      if (field != columnNames.end())
        entry.resolvedColumn = std::string(field->second);
      else if (table->complete)
        c.report(DiagnosticCode::UnknownColumn, entry.columnOrigin, "Db2 for i LABEL column was not found: " + *entry.column);
    }
    if (!used.emplace(entry.resolvedColumn.value_or(*entry.column), entry.style).second)
      c.report(DiagnosticCode::DuplicateAlias, entry.columnOrigin,
               "Db2 for i column label is repeated: " + *entry.column);
  }
  return label;
}

} // namespace quesail::sql::compiler
