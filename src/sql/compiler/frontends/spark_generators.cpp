#include "frontends.hpp"

#include <algorithm>

namespace navidog::sql::compiler {
namespace {
using Generator = SparkGeneratorKind;

std::pair<Generator, bool> sparkGenerator(std::string name, SqlExtension extension) {
  name = asciiUpper(name);
  const bool outer = extension != SqlExtension::Hive && name.size() > 6 &&
      name.compare(name.size() - 6, 6, "_OUTER") == 0;
  if (outer) name.resize(name.size() - 6);
  if (name == "EXPLODE") return {Generator::Explode, outer};
  if (name == "POSEXPLODE") return {Generator::PosExplode, outer};
  if (name == "INLINE") return {Generator::Inline, outer};
  return {Generator::Custom, false};
}

SqlType commonSparkMember(const std::vector<SqlType> &arguments, std::size_t first) {
  std::optional<SqlType> result;
  for (auto i = first; i < arguments.size(); i += 2) {
    auto input = arguments[i];
    if (input.family == TypeFamily::Null) continue;
    input.nullability = Nullability::Unknown;
    if (!result) result = std::move(input);
    else if (*result != input) {
      if (result->family == input.family && result->family == TypeFamily::Integer &&
          !result->arrayDimensions && !input.arrayDimensions) {
        if (input.bits.value_or(0) > result->bits.value_or(0)) result = std::move(input);
      } else if (!result->arrayDimensions && !input.arrayDimensions &&
                 ((result->family == TypeFamily::Integer && input.family == TypeFamily::Floating) ||
                  (result->family == TypeFamily::Floating && input.family == TypeFamily::Integer))) {
        if (input.family == TypeFamily::Floating) result = std::move(input);
      } else {
        return {};
      }
    }
  }
  return result.value_or(categoryType(ValueType::Null));
}
} // namespace

void SparkSqlParser::afterSelectFrom(SelectStatement &query) {
  const bool hive = context_.options.extension == SqlExtension::Hive;
  while (at("LATERAL") && at("VIEW", 1)) {
    const auto begin = take().range.begin;
    expect("VIEW");
    if (hive && !query.from) fail("Hive LATERAL VIEW requires a FROM relation");
    auto view = std::make_shared<BasicSparkLateralView<QualifiedName>>();
    view->outer = eat("OUTER");
    view->function = referencedName(NameCompletionKind::RowFunction);
    if (view->function.size() == 1) {
      const auto [kind, outer] = sparkGenerator(context_.ast.identifier(view->function.front().identifier),
                                                 context_.options.extension);
      view->kind = kind;
      view->outerFunction = outer;
    }
    expect("(");
    if (!at(")")) do {
      if (view->arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("LATERAL VIEW argument limit exceeded", DiagnosticCode::ResourceLimit);
      const auto argument = expression();
      requireScalar(argument);
      view->arguments.push_back(argument);
    } while (eat(","));
    expect(")");
    TableSource source;
    if (!at("AS") && nameToken()) source.alias = namePart();
    if (!source.alias && (hive || !at("AS")))
      fail("LATERAL VIEW expects a table alias or AS followed by output column names");
    if (eat("AS") || (!hive && nameToken())) do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("LATERAL VIEW output alias limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      source.columnAliases.push_back(namePart());
    } while (eat(","));
    if (hive && nameToken()) fail("Hive LATERAL VIEW column aliases require AS");
    source.lateralLeft = query.from;
    source.join = source.lateralLeft ? (view->outer || view->outerFunction ? JoinKind::Left : JoinKind::Cross) : JoinKind::First;
    source.range = view->origin = {begin, previous().range.end};
    source.sparkLateralView = std::move(view);
    Relation leaf;
    leaf.table = query.tables.size();
    leaf.range = source.range;
    const auto join = source.join;
    query.tables.push_back(std::move(source));
    const auto right = relation(query, std::move(leaf));
    if (!query.from) {
      query.from = right;
      continue;
    }
    Relation apply;
    apply.left = query.from;
    apply.right = right;
    apply.join = join;
    apply.lateral = apply.implicitLateral = true;
    apply.range = {query.relations[query.from - 1].range.begin, previous().range.end};
    query.from = relation(query, std::move(apply));
  }
}

std::optional<std::vector<ColumnDefinition>> sparkGeneratorColumns(
    const BasicSparkLateralView<std::vector<std::string>> &view, const SqlType &input, SqlExtension extension) {
  if (view.kind == Generator::Custom || view.arguments.size() != 1) return {};
  const bool hive = extension == SqlExtension::Hive;
  const bool padded = view.outer || view.outerFunction;
  std::vector<ColumnDefinition> result;
  const auto append = [&](std::string name, SqlType type, bool nonNull = false) {
    type.nullability = nonNull && !padded ? Nullability::NotNull : Nullability::Nullable;
    result.push_back({std::move(name), valueCategory(type), std::make_shared<const SqlType>(std::move(type)),
                      nonNull && !padded});
  };
  const bool map = !input.arrayDimensions && input.structured && input.structured->kind == StructuredTypeKind::Map;
  if (view.kind == Generator::Inline) {
    if (input.arrayDimensions != 1 || !input.structured || input.structured->kind != StructuredTypeKind::Row) return {};
    for (std::size_t i = 0; i < input.structured->fields.size(); ++i)
      append(input.structured->names[i], input.structured->fields[i]);
    return result;
  }
  if (!input.arrayDimensions && (!map || (hive && view.kind == Generator::PosExplode))) return {};
  if (view.kind == Generator::PosExplode) {
    auto position = categoryType(ValueType::Integer);
    position.bits = 32;
    position.unsignedInteger = false;
    append("pos", std::move(position), true);
  }
  if (map && input.structured->fields.size() == 2) {
    append("key", input.structured->fields[0], true);
    append("value", input.structured->fields[1]);
  } else if (input.arrayDimensions) {
    auto element = input;
    --element.arrayDimensions;
    append(hive && view.kind == Generator::PosExplode ? "val" : "col", std::move(element));
  } else {
    return {};
  }
  return result;
}

std::optional<SqlType> sparkConstructedType(const ModelStatement &query, const ModelExpression &call,
                                           const std::vector<SqlType> &arguments, Compilation *diagnostics) {
  if (call.kind != ExprKind::Call || call.name.size() != 1) return {};
  const auto name = asciiUpper(call.name.front());
  if (name != "MAP" && name != "NAMED_STRUCT") return {};
  SqlType result;
  if (arguments.size() % 2) {
    if (diagnostics)
      diagnostics->report(DiagnosticCode::RoutineArgumentCount, call.origin, name + " expects key/value pairs");
    return result;
  }
  auto structure = std::make_shared<StructuredSqlType>();
  structure->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  if (name == "MAP") {
    structure->fields = {commonSparkMember(arguments, 0), commonSparkMember(arguments, 1)};
  } else {
    for (std::size_t i = 0; i < arguments.size(); i += 2) {
      const auto &label = query.expressions.at(call.operands[i]);
      if (diagnostics) {
        checkStop(*diagnostics);
        if (label.kind != ExprKind::String && (label.binding ||
            (arguments[i].family != TypeFamily::Unknown && arguments[i].family != TypeFamily::String)))
          diagnostics->report(DiagnosticCode::InvalidQueryShape, label.origin, "NAMED_STRUCT field names require constant strings");
      }
      structure->names.push_back(label.kind == ExprKind::String ? label.value : std::string{});
      structure->fields.push_back(arguments[i + 1]);
    }
  }
  result.structured = std::move(structure);
  result.nullability = Nullability::NotNull;
  return result;
}

} // namespace navidog::sql::compiler
