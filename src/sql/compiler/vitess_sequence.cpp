#include "frontends/frontends.hpp"

#include <charconv>

namespace navidog::sql::compiler {

bool VitessParser::specializedSelect(SelectStatement &query) {
  using Cache = VitessSequenceCache;
  if (!at("SELECT")) return false;
  if ((at("DISTINCT", 1) || at("DISTINCTROW", 1) || at("ALL", 1)) && at("NEXT", 2))
    fail("Vitess SELECT NEXT cannot specify a set quantifier");
  const auto cache = at("SQL_CACHE", 1) ? Cache::Cache : at("SQL_NO_CACHE", 1) ? Cache::NoCache : Cache::Default;
  if (!at("NEXT", cache == Cache::Default ? 1 : 2)) return false;
  const auto begin = take().range.begin;
  if (cache != Cache::Default) take();
  const auto next = take();
  auto command = std::make_shared<VitessSequenceRead>();
  command->cache = cache;
  command->origin.begin = begin;

  Expr count;
  count.kind = ExprKind::Number;
  if (eat("VALUE")) {
    count.range = previous().range;
    count.value = "1";
    command->implicitCount = true;
  } else {
    const bool number = current().kind == TokenKind::Number &&
        current().value.find_first_not_of("0123456789") == std::string::npos;
    const bool bind = current().kind == TokenKind::Parameter &&
        !listBindAhead() && (current().value == "?" ||
        (current().value.size() > 1 && current().value[0] == ':' &&
         (current().value[1] < '0' || current().value[1] > '9')));
    if (!number && !bind)
      fail("Vitess SELECT NEXT requires VALUE or an unsigned integer or scalar bind followed by VALUES");
    auto token = take();
    count.kind = number ? ExprKind::Number : ExprKind::Parameter;
    count.range = token.range;
    count.value = std::move(token.value);
    expect("VALUES");
  }
  command->count = node(std::move(count));
  Expr nextValue;
  nextValue.kind = ExprKind::VitessSequenceValue;
  nextValue.range = {next.range.begin, previous().range.end};
  nextValue.operands.push_back(command->count);
  const auto value = node(std::move(nextValue));
  query.projections.push_back({value, {}});
  command->forSpelling = eat("FOR");
  if (!command->forSpelling) expect("FROM");
  TableSource source;
  source.range.begin = current().range.begin;
  noteReferencedName(NameCompletionKind::Relation);
  source.name = vSchemaObject();
  source.range.end = previous().range.end;
  Relation leaf;
  leaf.range = source.range;
  query.tables.push_back(std::move(source));
  query.from = relation(query, std::move(leaf));
  command->origin.end = previous().range.end;
  query.vitessSequence = std::move(command);
  return true;
}

void validateVitessSequence(Compilation &c, const ModelStatement &query, bool innerQuery) {
  const auto &sequence = *query.vitessSequence;
  if (innerQuery)
    c.report(DiagnosticCode::InvalidQueryShape, sequence.origin,
             "Vitess SELECT NEXT cannot allocate sequence values in a subquery, set operand or INSERT source");
  const auto &count = query.expressions.at(sequence.count);
  if (count.kind == ExprKind::Number) {
    std::int64_t number = 0;
    const auto parsed = std::from_chars(count.value.data(), count.value.data() + count.value.size(), number);
    if (parsed.ec != std::errc{} || number < 1)
      c.report(DiagnosticCode::InvalidQueryShape, count.origin,
               "Vitess sequence increment must be a positive signed 64-bit integer");
  }
  for (const auto &term : query.orderBy) {
    const auto &order = query.expressions.at(term.expression);
    if (order.kind == ExprKind::Number && order.value.find_first_not_of("0123456789") == std::string::npos)
      c.report(DiagnosticCode::InvalidQueryShape, order.origin,
               "Vitess cannot use a column position to order a sequence allocation");
  }
}

} // namespace navidog::sql::compiler
