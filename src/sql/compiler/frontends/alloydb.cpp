#include "frontends.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <set>

namespace navidog::sql::compiler {
namespace {

std::optional<std::uint64_t> indexInteger(std::string_view text) {
  if (!text.empty() && text.front() == '+') text.remove_prefix(1);
  if (text.empty()) return {};
  std::uint64_t parsed = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return {};
  return parsed;
}

std::optional<bool> indexBoolean(std::string_view value) {
  const auto name = asciiUpper(value);
  if (name == "TRUE" || name == "ON" || name == "YES" || name == "1") return true;
  if (name == "FALSE" || name == "OFF" || name == "NO" || name == "0") return false;
  return {};
}

} // namespace

std::pair<std::string, int> AlloyDbParser::binaryOperator() const {
  if (current().kind == TokenKind::Symbol && isAlloyDbVectorDistance(current().value))
    return {current().value, 70};
  return PostgreSQLParser::binaryOperator();
}

bool isAlloyDbVectorDistance(std::string_view op) {
  return op == "<->" || op == "<#>" || op == "<=>";
}

bool isAlloyDbVector(const SqlType &type) {
  return !type.arrayDimensions && !type.opaqueName.empty() && type.opaqueName.back() == "vector";
}

std::optional<std::uint64_t> alloyDbVectorLiteralSize(Compilation &c, const std::string &literal) {
  const auto *end = literal.data() + literal.size();
  auto *cursor = literal.data();
  const auto skipSpace = [&]() {
    while (cursor < end && std::string_view(" \t\r\n\v\f").find(*cursor) != std::string_view::npos) ++cursor;
  };
  skipSpace();
  if (cursor == end || *cursor++ != '[') return {};
  std::uint64_t dimensions = 0;
  while (cursor < end && dimensions < 16'000) {
    if ((dimensions & 255u) == 0) checkStop(c);
    skipSpace();
    char *parsed = nullptr;
    const auto value = std::strtof(cursor, &parsed);
    if (parsed == cursor || !std::isfinite(value)) return {};
    cursor = parsed;
    ++dimensions;
    skipSpace();
    if (cursor == end) return {};
    if (*cursor == ']') {
      ++cursor;
      skipSpace();
      return cursor == end ? std::optional{dimensions} : std::nullopt;
    }
    if (*cursor++ != ',') return {};
  }
  return {};
}

void validateAlloyDbIndex(Compilation &c, ModelStatement &statement) {
  if (!statement.ddl || statement.kind != StatementKind::Create || statement.ddl->object != ObjectKind::Index)
    return;
  auto &index = *statement.ddl;
  if (index.indexMethod != std::vector<std::string>{"scann"}) return;
  auto &scann = index.alloyDbScann.emplace();
  scann.origin = statement.origin;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (index.unique || !index.includeColumns.empty() || index.postgresIndexNullsDistinct)
    report(statement.origin, "AlloyDB ScaNN does not support UNIQUE, INCLUDE or NULLS DISTINCT index clauses");
  if (index.keys.size() != 1) {
    report(statement.origin, "AlloyDB ScaNN indexes require one vector key");
  } else {
    const auto &key = index.keys.front();
    const auto &expression = statement.expressions.at(key.expression);
    const auto &classes = key.operatorClass;
    if (!classes.empty()) {
      const auto &name = classes.back();
      if (name == "l2") scann.distance = AlloyDbDistance::L2;
      else if (name == "dot_product") scann.distance = AlloyDbDistance::DotProduct;
      else if (name == "cosine") scann.distance = AlloyDbDistance::Cosine;
      else report(expression.origin, "AlloyDB ScaNN distance operator class must be l2, dot_product, or cosine");
    }
    if (!key.collation.empty() || key.descending || !key.nulls.empty() || !key.operatorClassOptions.empty())
      report(expression.origin, "AlloyDB ScaNN keys do not support ordering, collations or operator-class options");
    const auto type = [&]() -> SqlType {
      if (expression.castType)
        return resolveDeclaredType(*expression.castType, c.model.sourceProfile(), TypeUse::Cast).type;
      if (!expression.binding || expression.binding->scope != statement.id ||
          expression.binding->table >= statement.tables.size()) return {};
      const auto &table = statement.tables[expression.binding->table].definition;
      if (!table || expression.binding->column >= table->columns.size()) return {};
      const auto &column = table->columns[expression.binding->column];
      return column.sqlType ? *column.sqlType : categoryType(column.type);
    }();
    if (isAlloyDbVector(type)) scann.dimensions = type.length;
    else if (type.family != TypeFamily::Unknown || type.arrayDimensions)
      report(expression.origin, "AlloyDB ScaNN key must have vector type");
  }

  const auto &release = c.options.nativeProductVersion;
  const auto postgresMajor = c.options.postgresMajor.value_or(release ? release->major : 17);
  const bool documentedLegacy = release && release->major <= 17;
  const auto maxLeaves = documentedLegacy ? 1'048'576ULL :
      postgresMajor <= 16 ? 30'000'000ULL : 104'857'600ULL;
  const auto maxLevels = documentedLegacy ? 2ULL : 3ULL;
  std::set<std::vector<std::string>> seen;
  for (const auto &option : index.postgresIndexStorage) {
    checkStop(c);
    const auto &arg = option.argument;
    if (!seen.insert(option.name).second) {
      report(arg.range, "duplicate AlloyDB ScaNN index option");
      continue;
    }
    if (option.name.empty()) continue;
    const auto &name = option.name.back();
    if (name == "num_leaves" || name == "max_num_levels") {
      const auto parsed = indexInteger(arg.value);
      if (!parsed || !*parsed || *parsed > (name == "num_leaves" ? maxLeaves : maxLevels))
        report(arg.range, "AlloyDB ScaNN " + name + " is outside its supported integer range");
      else if (name == "num_leaves") scann.leaves = *parsed;
      else scann.levels = *parsed;
    } else if (name == "mode") {
      const auto mode = asciiUpper(arg.value);
      if (mode == "AUTO") scann.mode = AlloyDbScannMode::Auto;
      else if (mode == "MANUAL") scann.mode = AlloyDbScannMode::Manual;
      else report(arg.range, "AlloyDB ScaNN mode requires AUTO or MANUAL");
    } else if (name == "quantizer") {
      const auto quantizer = asciiUpper(arg.value);
      if (quantizer == "FLAT") scann.quantizer = AlloyDbQuantizer::Flat;
      else if (quantizer == "SQ8") scann.quantizer = AlloyDbQuantizer::Sq8;
      else if (quantizer == "AH") scann.quantizer = AlloyDbQuantizer::Ah;
      else report(arg.range, "unknown AlloyDB ScaNN quantizer");
    } else if (name == "optimization") {
      const auto choice = asciiUpper(arg.value);
      if (choice == "BALANCED") scann.optimization = AlloyDbScannOptimization::Balanced;
      else if (choice == "SEARCH_OPTIMIZED") scann.optimization = AlloyDbScannOptimization::Search;
      else report(arg.range, "AlloyDB ScaNN optimization requires BALANCED or SEARCH_OPTIMIZED");
    } else if (name == "auto_maintenance" || name == "enable_pca") {
      const auto value = arg.kind == TokenKind::End ? std::optional<bool>{true} : indexBoolean(arg.value);
      if (!value) report(arg.range, "AlloyDB ScaNN " + name + " requires a boolean value");
      else if (name == "enable_pca") scann.pca = value;
      else scann.autoMaintenance = value;
    }
  }
  if (scann.mode == AlloyDbScannMode::Auto && (scann.leaves || scann.levels || scann.quantizer))
    report(statement.origin, "AlloyDB ScaNN AUTO mode chooses its own tree and quantizer settings");
  if (scann.mode == AlloyDbScannMode::Manual && !scann.leaves)
    report(statement.origin, "AlloyDB ScaNN MANUAL mode requires num_leaves");
  if (scann.optimization && scann.mode != AlloyDbScannMode::Auto)
    report(statement.origin, "AlloyDB ScaNN optimization requires MODE='AUTO'");
}

} // namespace navidog::sql::compiler
