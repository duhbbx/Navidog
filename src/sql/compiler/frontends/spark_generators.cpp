#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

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
  if (!outer && name == "STACK") return {Generator::Stack, false};
  if (!outer && name == "JSON_TUPLE") return {Generator::JsonTuple, false};
  if (extension == SqlExtension::Hive && name == "PARSE_URL_TUPLE") return {Generator::ParseUrlTuple, false};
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

bool SparkSqlParser::dialectRowSourceAhead() const {
  const auto extension = context_.options.extension;
  if (extension != SqlExtension::None && extension != SqlExtension::DatabricksSql) return false;
  std::size_t ahead = at("LATERAL") ? 1 : 0;
  for (unsigned part = 0; part < 4; ++part) {
    const auto index = cursor_ + ahead;
    if (index >= tokens_.size()) return false;
    const auto kind = tokens_[index].kind;
    if (kind != TokenKind::Identifier && kind != TokenKind::Word) return false;
    if (at("(", ahead + 1)) return true;
    if (!at(".", ahead + 1)) return false;
    ahead += 2;
  }
  return false;
}

std::shared_ptr<BasicSparkGenerator<QualifiedName>> SparkSqlParser::readGenerator(
    SparkGeneratorSite site, std::size_t begin) {
  const auto extension = context_.options.extension;
  const bool databricks = extension == SqlExtension::DatabricksSql;
  const auto &version = context_.options.nativeProductVersion;
  const auto atLeast = [&](int major, int minor) { return !version || version->couldMeet(major, minor); };
  auto source = std::make_shared<BasicSparkGenerator<QualifiedName>>();
  source->site = site;
  source->outer = site == SparkGeneratorSite::LateralView && eat("OUTER");
  source->function = referencedName(NameCompletionKind::RowFunction);
  if (source->function.size() == 1) {
    const auto name = context_.ast.identifier(source->function.front().identifier);
    const auto [kind, outer] = sparkGenerator(name, extension);
    source->kind = kind;
    source->outerFunction = outer;
    if (site == SparkGeneratorSite::TableReference && asciiUpper(name) == "RANGE") source->kind = Generator::Range;
  }
  if (site == SparkGeneratorSite::TableReference) {
    if (source->function.size() > 1 && !databricks)
      fail("Spark table-valued function names must be unqualified");
    if (source->kind != Generator::Custom && source->kind != Generator::Range &&
        !atLeast(databricks ? 12 : 3, databricks ? 2 : 4))
      fail("this version requires these generators to be used with LATERAL VIEW or in the SELECT list",
           DiagnosticCode::UnsupportedVersion);
  }
  expect("(");
  std::unordered_set<std::string> named;
  if (!at(")")) do {
    if (source->arguments.size() >= context_.options.limits.columnsPerQuery)
      fail("row generator argument limit exceeded", DiagnosticCode::ResourceLimit);
    std::optional<NamePart> parameter;
    if (site == SparkGeneratorSite::TableReference && nameToken() && at("=>", 1)) {
      parameter = namePart();
      const auto name = asciiUpper(context_.ast.identifier(parameter->identifier));
      if (!(databricks ? atLeast(13, 3) : atLeast(3, 5)))
        fail("named table-valued function arguments require a newer server version", DiagnosticCode::UnsupportedVersion);
      if ((source->kind == Generator::PosExplode || source->kind == Generator::Inline) &&
          databricks && !atLeast(16, 1))
        fail("this named row generator argument requires Databricks Runtime 16.1", DiagnosticCode::UnsupportedVersion);
      if (!named.insert(name).second)
        fail("duplicate named table-valued function argument", DiagnosticCode::RoutineArgumentName);
      expect("=>");
    } else if (!named.empty()) {
      fail("a positional argument cannot follow a named table-valued function argument");
    }
    auto argument = expression();
    requireScalar(argument);
    if (parameter)
      argument = node({ExprKind::NamedArgument, {parameter->range.begin, previous().range.end}, "=>", {*parameter}, {argument}});
    source->arguments.push_back(argument);
  } while (eat(","));
  expect(")");
  source->origin = {begin, previous().range.end};
  return source;
}

TableSource SparkSqlParser::dialectRowSource() {
  TableSource source;
  const auto begin = current().range.begin;
  source.sourceLateralKeyword = eat("LATERAL");
  source.sparkGenerator = readGenerator(SparkGeneratorSite::TableReference, begin);
  source.alias = alias(true);
  if (source.alias && eat("(")) {
    do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("table-valued function column alias limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      source.columnAliases.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  source.range = {begin, previous().range.end};
  return source;
}

void SparkSqlParser::afterSelectFrom(SelectStatement &query) {
  const bool hive = context_.options.extension == SqlExtension::Hive;
  while (at("LATERAL") && at("VIEW", 1)) {
    const auto begin = take().range.begin;
    expect("VIEW");
    if (hive && !query.from) fail("Hive LATERAL VIEW requires a FROM relation");
    auto view = readGenerator(SparkGeneratorSite::LateralView, begin);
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
    source.sparkGenerator = std::move(view);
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

namespace {

bool unknownSparkType(const SqlType &type) {
  return type.family == TypeFamily::Unknown && !type.structured && type.opaqueName.empty() && !type.arrayDimensions;
}

bool sparkString(const SqlType &type, bool hive) {
  return !type.arrayDimensions && (type.family == TypeFamily::String ||
      (!hive && (type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter)));
}

bool sparkStackTypesAgree(const SqlType &left, const SqlType &right, bool hive, std::size_t depth = 0) {
  if (depth >= 32 || unknownSparkType(left) || unknownSparkType(right)) return true;
  if (left.arrayDimensions != right.arrayDimensions) return false;
  if (left.structured || right.structured) {
    if (!left.structured || !right.structured || left.structured->kind != right.structured->kind ||
        left.structured->fields.size() != right.structured->fields.size()) return false;
    if (left.structured->kind == StructuredTypeKind::Row && left.structured->names != right.structured->names)
      return false;
    for (std::size_t i = 0; i < left.structured->fields.size(); ++i) {
      if (!sparkStackTypesAgree(left.structured->fields[i], right.structured->fields[i], hive, depth + 1)) return false;
    }
    return true;
  }
  if (valueCategory(left) == ValueType::Binary && valueCategory(right) == ValueType::Binary) return true;
  if (sparkString(left, hive) && sparkString(right, hive)) return true;
  if (left.family == TypeFamily::Numeric || right.family == TypeFamily::Numeric)
    return valueCategory(left) == valueCategory(right) ||
        (valueCategory(left) == ValueType::Integer && valueCategory(right) == ValueType::Decimal) ||
        (valueCategory(left) == ValueType::Decimal && valueCategory(right) == ValueType::Integer);
  const auto agrees = [](const auto &a, const auto &b) { return !a || !b || a == b; };
  return left.family == right.family && left.opaqueName == right.opaqueName &&
      agrees(left.bits, right.bits) && agrees(left.precision, right.precision) &&
      agrees(left.scale, right.scale) && agrees(left.length, right.length);
}

enum class ConstantStatus { Unknown, Value, Null, NonConstant };
struct IntegerConstant {
  ConstantStatus status = ConstantStatus::Unknown;
  std::int64_t value = 0;
};

bool sparkInt32(std::int64_t value) {
  return value >= std::numeric_limits<std::int32_t>::min() && value <= std::numeric_limits<std::int32_t>::max();
}

IntegerConstant sparkIntegerConstant(const ModelStatement &query, ExprId id, std::size_t depth = 0) {
  if (depth >= 32) return {};
  const auto &entry = query.expressions.at(id);
  if (entry.kind == ExprKind::Null) return {ConstantStatus::Null};
  if (entry.binding || entry.rowBinding || entry.query || entry.kind == ExprKind::Name ||
      entry.kind == ExprKind::Variable) return {ConstantStatus::NonConstant};
  if (entry.kind == ExprKind::Number) {
    std::string_view text = entry.value;
    if (text.empty()) return {};
    if (std::string_view("YySsLl").find(text.back()) != text.npos) text.remove_suffix(1);
    std::int64_t value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec == std::errc{} && parsed.ptr == end) return {ConstantStatus::Value, value};
    return {};
  }
  if (entry.kind == ExprKind::Cast && entry.operands.size() == 1) {
    auto result = sparkIntegerConstant(query, entry.operands.front(), depth + 1);
    if (result.status != ConstantStatus::Value) return result;
    if (!entry.castType || entry.castType->name.size() != 1 || entry.castType->arrayDimensions) return {};
    const auto target = asciiUpper(entry.castType->name.front());
    if (target == "BIGINT") return result;
    if ((target == "INT" || target == "INTEGER") && sparkInt32(result.value)) return result;
    return {};
  }
  if (entry.kind == ExprKind::Unary && entry.operands.size() == 1 &&
      (entry.value == "-" || entry.value == "+")) {
    auto operand = sparkIntegerConstant(query, entry.operands.front(), depth + 1);
    if (operand.status == ConstantStatus::Value && entry.value == "-") {
      if (operand.value == std::numeric_limits<std::int64_t>::min()) return {};
      operand.value = -operand.value;
    }
    return operand;
  }
  if (entry.kind != ExprKind::Binary || entry.operands.size() != 2 ||
      (entry.value != "+" && entry.value != "-" && entry.value != "*" && entry.value != "%")) return {};
  const auto left = sparkIntegerConstant(query, entry.operands.front(), depth + 1);
  const auto right = sparkIntegerConstant(query, entry.operands.back(), depth + 1);
  if (left.status == ConstantStatus::NonConstant || right.status == ConstantStatus::NonConstant) return {ConstantStatus::NonConstant};
  if (left.status == ConstantStatus::Null || right.status == ConstantStatus::Null) return {ConstantStatus::Null};
  if (left.status != ConstantStatus::Value || right.status != ConstantStatus::Value ||
      !sparkInt32(left.value) || !sparkInt32(right.value)) return {};
  if (entry.value == "%") {
    if (!right.value) return {};
    return {ConstantStatus::Value, left.value % right.value};
  }
  const auto value = entry.value == "+" ? left.value + right.value :
      entry.value == "-" ? left.value - right.value : left.value * right.value;
  return sparkInt32(value) ? IntegerConstant{ConstantStatus::Value, value} : IntegerConstant{};
}
} // namespace

std::optional<std::vector<ColumnDefinition>> sparkGeneratorColumns(
    const ModelStatement &query, const BasicSparkGenerator<std::vector<std::string>> &view,
    const std::vector<SqlType> &arguments, SqlExtension extension, Compilation *diagnostics) {
  if (view.kind == Generator::Custom) return {};
  const bool hive = extension == SqlExtension::Hive;
  const bool padded = view.outer || view.outerFunction;
  const bool tuple = view.kind == Generator::JsonTuple || view.kind == Generator::ParseUrlTuple;
  const auto arity = arguments.size();
  const auto report = [&](DiagnosticCode code, SourceRange range, std::string message) {
    if (diagnostics) diagnostics->report(code, range, std::move(message));
  };
  const auto argumentError = [&](std::size_t index, std::string message) {
    report(DiagnosticCode::InvalidQueryShape, query.expressions.at(view.arguments[index]).origin, std::move(message));
  };
  if (diagnostics && view.site == SparkGeneratorSite::TableReference) {
    const bool databricks = extension == SqlExtension::DatabricksSql;
    std::string_view formal;
    if (view.kind == Generator::Explode || (databricks && view.kind == Generator::PosExplode))
      formal = "COLLECTION";
    else if (databricks && view.kind == Generator::Inline)
      formal = "INPUT";
    for (const auto id : view.arguments) {
      const auto &argument = query.expressions.at(id);
      if (argument.kind == ExprKind::NamedArgument &&
          (argument.name.empty() || asciiUpper(argument.name.front()) != formal))
        report(DiagnosticCode::RoutineArgumentName, argument.origin, "unrecognized named table-valued function argument");
    }
  }
  if (tuple || view.kind == Generator::Stack) {
    if (arity < 2) {
      report(DiagnosticCode::RoutineArgumentCount, view.origin, "this row generator requires at least two arguments");
      return {};
    }
  } else if (view.kind == Generator::Range) {
    if (!arity || arity > 4) {
      report(DiagnosticCode::RoutineArgumentCount, view.origin, "RANGE expects one to four arguments");
      return {};
    }
  } else if (arity != 1) {
    report(DiagnosticCode::RoutineArgumentCount, view.origin, "this row generator requires one argument");
    return {};
  }
  std::vector<ColumnDefinition> result;
  const auto append = [&](std::string name, SqlType type, bool nonNull = false) {
    type.nullability = nonNull && !padded ? Nullability::NotNull : Nullability::Nullable;
    result.push_back({std::move(name), valueCategory(type), std::make_shared<const SqlType>(std::move(type)),
                      nonNull && !padded});
  };
  if (view.kind == Generator::Range) {
    for (std::size_t i = 0; i < arity; ++i) {
      const auto &argument = arguments[i];
      const auto constant = sparkIntegerConstant(query, view.arguments[i]);
      const bool coercible = !argument.arrayDimensions && !argument.structured &&
          (valueCategory(argument) == ValueType::Integer || valueCategory(argument) == ValueType::Decimal ||
           sparkString(argument, false));
      if (constant.status == ConstantStatus::NonConstant)
        argumentError(i, "RANGE requires constant arguments");
      else if (constant.status == ConstantStatus::Null || (!coercible && !unknownSparkType(argument)))
        argumentError(i, "RANGE arguments must be non-null integral values or coercible to an integer");
      else if (constant.status == ConstantStatus::Value && i == 2 && !constant.value)
        argumentError(i, "RANGE step cannot be zero");
      else if (constant.status == ConstantStatus::Value && i == 3 &&
               (constant.value < 1 || !sparkInt32(constant.value)))
        argumentError(i, "RANGE partition count requires a positive INT");
    }
    auto id = categoryType(ValueType::Integer);
    id.bits = 64;
    id.unsignedInteger = false;
    append("id", std::move(id), true);
    return result;
  }
  if (tuple) {
    const auto name = view.kind == Generator::JsonTuple ? "JSON_TUPLE" : "PARSE_URL_TUPLE";
    for (std::size_t i = 0; i < arity; ++i) {
      if (diagnostics) checkStop(*diagnostics);
      if (!unknownSparkType(arguments[i]) && !sparkString(arguments[i], hive))
        argumentError(i, std::string(name) + " arguments must be strings");
      if (i) append("c" + std::to_string(i - 1), categoryType(ValueType::String));
    }
    return result;
  }
  const auto &input = arguments.front();
  if (view.kind == Generator::Stack) {
    const auto rows = sparkIntegerConstant(query, view.arguments.front());
    const bool intCount = !input.arrayDimensions && !input.structured && input.family == TypeFamily::Integer &&
        (!input.bits || input.bits == 32);
    if (rows.status == ConstantStatus::Null ||
        (rows.status == ConstantStatus::Value && (rows.value < 1 || rows.value > std::numeric_limits<std::int32_t>::max()))) {
      argumentError(0, "STACK row count must be a positive INT");
      return {};
    }
    if ((!unknownSparkType(input) && !intCount) || (!hive && rows.status == ConstantStatus::NonConstant)) {
      argumentError(0, "STACK row count requires a constant INT");
      return {};
    }
    if (rows.status != ConstantStatus::Value) return {};
    const auto columns = 1 + (arity - 2) / static_cast<std::size_t>(rows.value);
    std::vector<std::optional<SqlType>> inferred(columns);
    std::vector<bool> unknown(columns, false);
    for (std::size_t i = 1; i < arity; ++i) {
      if (diagnostics) checkStop(*diagnostics);
      const auto column = (i - 1) % columns;
      auto &found = inferred[column];
      const auto &next = arguments[i];
      if (next.family == TypeFamily::Null && !next.arrayDimensions) continue;
      if (unknownSparkType(next)) {
        unknown[column] = true;
        continue;
      }
      if (!found) found = next;
      else if (!sparkStackTypesAgree(*found, next, hive))
        argumentError(i, "STACK values in the same output column must have the same type");
    }
    for (std::size_t i = 0; i < columns; ++i)
      append("col" + std::to_string(i), std::move(inferred[i]).value_or(
          categoryType(unknown[i] ? ValueType::Unknown : ValueType::Null)));
    return result;
  }
  const bool map = !input.arrayDimensions && input.structured && input.structured->kind == StructuredTypeKind::Map;
  if (view.kind == Generator::Inline) {
    if (input.arrayDimensions != 1 || !input.structured || input.structured->kind != StructuredTypeKind::Row) {
      if (!unknownSparkType(input)) argumentError(0, "INLINE requires an array of STRUCT values");
      return {};
    }
    for (std::size_t i = 0; i < input.structured->fields.size(); ++i)
      append(input.structured->names[i], input.structured->fields[i]);
    return result;
  }
  if (!input.arrayDimensions && (!map || (hive && view.kind == Generator::PosExplode))) {
    if (!unknownSparkType(input))
      argumentError(0, hive && view.kind == Generator::PosExplode ? "Hive POSEXPLODE requires an array" :
                    "the row generator requires an array or map");
    return {};
  }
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
