#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>
#include <unordered_set>

namespace navidog::sql::compiler {
const char *partitionOperationName(PartitionOperationKind kind) {
  switch (kind) {
  case PartitionOperationKind::Remove: return "REMOVE PARTITIONING";
  case PartitionOperationKind::Add: return "ADD PARTITION";
  case PartitionOperationKind::Reorganize: return "REORGANIZE PARTITION";
  case PartitionOperationKind::Coalesce: return "COALESCE PARTITION";
  case PartitionOperationKind::Drop: return "DROP PARTITION";
  case PartitionOperationKind::Truncate: return "TRUNCATE PARTITION";
  case PartitionOperationKind::Analyze: return "ANALYZE PARTITION";
  case PartitionOperationKind::Check: return "CHECK PARTITION";
  case PartitionOperationKind::Optimize: return "OPTIMIZE PARTITION";
  case PartitionOperationKind::Rebuild: return "REBUILD PARTITION";
  case PartitionOperationKind::Repair: return "REPAIR PARTITION";
  case PartitionOperationKind::Exchange: return "EXCHANGE PARTITION";
  case PartitionOperationKind::DiscardTablespace: return "DISCARD PARTITION";
  case PartitionOperationKind::ImportTablespace: return "IMPORT PARTITION";
  }
  return "";
}

PartitionValue Parser::mysqlPartitionValue(bool allowMaximum) {
  PartitionValue value;
  value.origin.begin = current().range.begin;
  if (at("MAXVALUE")) {
    if (!allowMaximum) fail("MAXVALUE is only allowed in a RANGE partition bound");
    take();
    value.maximum = true;
  } else {
    value.expression = expression();
    requireScalar(value.expression);
  }
  value.origin.end = previous().range.end;
  return value;
}

void Parser::mysqlPartition(DdlSyntax &ddl) {
  ddl.partition = mysqlPartitionSpec(ddl.temporary);
}

BasicTablePartition<NamePart> Parser::mysqlPartitionSpec(bool temporary) {
  constexpr std::uint32_t maximumPartitions = 8192;
  const bool mysql = context_.dialect == Dialect::MySQL;
  BasicTablePartition<NamePart> partition;
  partition.origin.begin = current().range.begin;
  expect("PARTITION");
  expect("BY");
  if (temporary)
    fail("temporary tables cannot be partitioned", DiagnosticCode::InvalidQueryShape);
  partition.linear = eat("LINEAR");
  if (eat("HASH")) partition.method = PartitionMethod::Hash;
  else if (eat("KEY")) partition.method = PartitionMethod::Key;
  else if (mysql && !partition.linear && eat("RANGE")) partition.method = PartitionMethod::Range;
  else if (mysql && !partition.linear && eat("LIST")) partition.method = PartitionMethod::List;
  else fail("expected a supported partition method (HASH, KEY, RANGE or LIST)",
            DiagnosticCode::UnsupportedSyntax);

  const bool range = partition.method == PartitionMethod::Range;
  const bool list = partition.method == PartitionMethod::List;
  const bool key = partition.method == PartitionMethod::Key;
  partition.columnList = (range || list) && eat("COLUMNS");
  const auto readKey = [&](auto &layout, bool columns, bool allowImplicitKey) {
    if (layout.method == PartitionMethod::Key && eat("ALGORITHM")) {
      expect("=");
      const auto algorithm = ddlUnsignedInteger();
      if (algorithm != 1 && algorithm != 2) fail("KEY partition ALGORITHM requires 1 or 2");
      layout.algorithm = static_cast<std::uint32_t>(algorithm);
    }
    expect("(");
    if (columns) {
      if (!allowImplicitKey || !at(")")) do {
        if (layout.columns.size() >= context_.options.limits.columnsPerQuery)
          fail("partition column limit exceeded", DiagnosticCode::ResourceLimit);
        layout.columns.push_back(namePart());
      } while (eat(","));
    } else if (nameToken() && at(")", 1)) {
      layout.columns.push_back(namePart());
    } else {
      if (!mysql)
        fail("this frontend supports HASH partitioning on a direct integer column", DiagnosticCode::UnsupportedSyntax);
      layout.keyExpression = expression();
      requireScalar(layout.keyExpression);
    }
    expect(")");
  };
  const auto readCount = [&](std::string_view keyword) -> std::optional<std::uint32_t> {
    if (!eat(keyword)) return {};
    const auto count = ddlUnsignedInteger();
    if (!count || count > maximumPartitions)
      fail(std::string(keyword) + " requires an integer between 1 and 8192", DiagnosticCode::InvalidQueryShape);
    return static_cast<std::uint32_t>(count);
  };
  readKey(partition, key || partition.columnList, key);
  partition.count = readCount("PARTITIONS");
  if (at("SUBPARTITION")) {
    if (!mysql) fail("subpartition layout is not supported by this frontend", DiagnosticCode::UnsupportedSyntax);
    if (!range && !list) fail("subpartitioning requires RANGE or LIST", DiagnosticCode::InvalidQueryShape);
    auto &sub = partition.subpartition.emplace();
    sub.origin.begin = take().range.begin;
    expect("BY");
    sub.linear = eat("LINEAR");
    if (eat("KEY")) sub.method = PartitionMethod::Key;
    else expect("HASH");
    readKey(sub, sub.method == PartitionMethod::Key, false);
    sub.count = readCount("SUBPARTITIONS");
    sub.origin.end = previous().range.end;
  }
  if (!mysql && at("("))
    fail("this frontend does not cover explicit partition definitions", DiagnosticCode::UnsupportedSyntax);
  if ((range || list) && !at("(")) fail("RANGE and LIST require explicit partition definitions");
  if (at("(")) {
    std::optional<PartitionMethod> method = partition.method;
    mysqlPartitionDefinitions(partition.definitions, method, partition.columnList ? partition.columns.size() : 1,
                              bool(partition.subpartition), partition.columnList);
    if (partition.count && *partition.count != partition.definitions.size())
      fail("PARTITIONS count must match the number of explicit definitions", DiagnosticCode::InvalidQueryShape);
  }
  partition.origin.end = previous().range.end;
  return partition;
}

void Parser::mysqlPartitionSelection(TableSource &table) {
  if ((context_.dialect != Dialect::MySQL && context_.dialect != Dialect::TiDB) ||
      (context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::MySqlNdb) ||
      !at("PARTITION")) return;
  table.partitionSelectionRange.begin = take().range.begin;
  expect("(");
  do {
    syntaxNode();
    if (table.partitionSelection.size() >= 8192)
      fail("partition list exceeds 8192 names", DiagnosticCode::ResourceLimit);
    table.partitionSelection.push_back(namePart());
  } while (eat(","));
  expect(")");
  table.partitionSelectionRange.end = previous().range.end;
}

void Parser::mysqlPartitionDefinitions(std::vector<PartitionDefinition<NamePart>> &definitions,
                                       std::optional<PartitionMethod> &method, std::optional<std::size_t> width,
                                       bool allowSubpartitions, bool columnList) {
  const auto tuple = [&](bool allowMaximum, bool parenthesized) {
    std::vector<PartitionValue> values;
    if (parenthesized) expect("(");
    do {
      if (width && values.size() == *width) fail("partition value tuple has too many columns");
      if (values.size() >= context_.options.limits.columnsPerQuery)
        fail("partition tuple width limit exceeded", DiagnosticCode::ResourceLimit);
      values.push_back(mysqlPartitionValue(allowMaximum));
    } while (parenthesized && eat(","));
    if (width && values.size() != *width) fail("partition value tuple must match the partition column list");
    width = values.size();
    if (parenthesized) expect(")");
    return values;
  };
  const auto readStorage = [&](auto &definition) {
    while (at("ENGINE") || at("STORAGE") || at("COMMENT")) {
      if (eat("COMMENT")) {
        if (definition.comment) fail("duplicate partition COMMENT");
        eat("=");
        if (current().kind != TokenKind::String) fail("partition COMMENT requires a string literal");
        definition.comment = take().value;
      } else {
        eat("STORAGE");
        expect("ENGINE");
        if (definition.engine) fail("duplicate partition ENGINE");
        eat("=");
        definition.engine = namePart();
      }
    }
  };
  const bool inferMethod = !method;
  std::size_t explicitSubpartitions = 0;
  expect("(");
  do {
    syntaxNode();
    if (definitions.size() == 8192)
      fail("MySQL permits at most 8192 partitions", DiagnosticCode::ResourceLimit);
    auto &definition = definitions.emplace_back();
    definition.origin.begin = current().range.begin;
    expect("PARTITION");
    definition.name = namePart();
    if (!method) {
      method = !at("VALUES") ? PartitionMethod::Hash :
          at("LESS", 1) ? PartitionMethod::Range : PartitionMethod::List;
    }
    if (*method == PartitionMethod::Range) {
      expect("VALUES");
      expect("LESS");
      expect("THAN");
      if (!columnList && width.value_or(1) == 1 && at("MAXVALUE")) {
        definition.values.push_back({mysqlPartitionValue(true)});
        width = 1;
      } else {
        definition.values.push_back(tuple(true, true));
      }
    } else if (*method == PartitionMethod::List) {
      expect("VALUES");
      expect("IN");
      expect("(");
      do {
        if (width == 1 && at("(")) fail("row expressions require multiple LIST COLUMNS fields");
        const bool nested = width ? *width > 1 : at("(");
        auto values = tuple(false, nested);
        if (inferMethod && nested && values.size() == 1)
          fail("row expressions require multiple LIST COLUMNS fields");
        definition.values.push_back(std::move(values));
      } while (eat(","));
      expect(")");
    }
    readStorage(definition);
    if (allowSubpartitions && (*method == PartitionMethod::Range || *method == PartitionMethod::List) && eat("(")) {
      do {
        syntaxNode();
        if (++explicitSubpartitions > 8192)
          fail("MySQL permits at most 8192 subpartitions", DiagnosticCode::ResourceLimit);
        auto &sub = definition.subpartitions.emplace_back();
        sub.origin.begin = current().range.begin;
        expect("SUBPARTITION");
        sub.name = namePart();
        readStorage(sub);
        sub.origin.end = previous().range.end;
      } while (eat(","));
      expect(")");
    }
    definition.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
}

bool Parser::mysqlPartitionAlter(DdlSyntax &ddl, bool afterComma) {
  if (context_.dialect != Dialect::MySQL) return false;
  if (at("PARTITION") && at("BY", 1)) {
    if (afterComma) fail("PARTITION BY follows other ALTER TABLE actions without a comma");
    mysqlPartition(ddl);
    return true;
  }

  using Kind = PartitionOperationKind;
  std::optional<Kind> kind;
  if (at("REMOVE") && at("PARTITIONING", 1)) {
    kind = Kind::Remove;
  } else if (at("PARTITION", 1)) {
    if (at("ADD")) kind = Kind::Add;
    else if (at("REORGANIZE")) kind = Kind::Reorganize;
    else if (at("COALESCE")) kind = Kind::Coalesce;
    else if (at("DROP")) kind = Kind::Drop;
    else if (at("TRUNCATE")) kind = Kind::Truncate;
    else if (at("ANALYZE")) kind = Kind::Analyze;
    else if (at("CHECK")) kind = Kind::Check;
    else if (at("OPTIMIZE")) kind = Kind::Optimize;
    else if (at("REBUILD")) kind = Kind::Rebuild;
    else if (at("REPAIR")) kind = Kind::Repair;
    else if (at("EXCHANGE")) kind = Kind::Exchange;
    else if (at("DISCARD")) kind = Kind::DiscardTablespace;
    else if (at("IMPORT")) kind = Kind::ImportTablespace;
  }
  if (!kind) return false;
  const bool hasDirectives = !ddl.mysqlAlterDirectives.empty();
  const bool addOrDrop = *kind == Kind::Add || *kind == Kind::Drop;
  if (afterComma && !(hasDirectives && ddl.actions.empty() && addOrDrop))
    fail("only ADD or DROP PARTITION can follow standalone online ALTER options and a comma");
  if (!afterComma && hasDirectives && *kind != Kind::Remove)
    fail("this partition operation requires its own ALTER TABLE statement or a preceding comma");
  if (*kind != Kind::Remove && !ddl.actions.empty())
    fail("this partition operation requires its own ALTER TABLE statement");
  auto &operation = ddl.partitionOperation.emplace();
  operation.kind = *kind;
  operation.origin.begin = take().range.begin;
  take(); // PARTITION or PARTITIONING
  switch (*kind) {
  case Kind::Remove:
    break;
  case Kind::Add:
    if (at("(")) {
      mysqlPartitionDefinitions(operation.definitions, operation.partitionMethod, {}, true, false);
      break;
    }
    expect("PARTITIONS");
    [[fallthrough]];
  case Kind::Coalesce: {
    const auto count = ddlUnsignedInteger();
    if (!count || count > 8192)
      fail("partition count must be between 1 and 8192", DiagnosticCode::InvalidQueryShape);
    operation.count = static_cast<std::uint32_t>(count);
    break;
  }
  case Kind::Exchange:
    operation.targets.push_back(namePart());
    expect("WITH");
    expect("TABLE");
    operation.exchangeTable = referencedName(NameCompletionKind::Table);
    if (operation.exchangeTable.size() > 2) fail("EXCHANGE PARTITION requires a table or database-qualified table");
    if (at("WITH") || at("WITHOUT")) {
      operation.validation = eat("WITH");
      if (!*operation.validation) expect("WITHOUT");
      expect("VALIDATION");
    }
    break;
  case Kind::Reorganize:
    if (at(";") || current().kind == TokenKind::End) break;
    do {
      syntaxNode();
      if (operation.targets.size() >= 8192)
        fail("partition list exceeds 8192 names", DiagnosticCode::ResourceLimit);
      operation.targets.push_back(namePart());
    } while (eat(","));
    expect("INTO");
    mysqlPartitionDefinitions(operation.definitions, operation.partitionMethod, {}, true, false);
    break;
  default:
    if (*kind != Kind::Drop && eat("ALL")) {
      operation.all = true;
    } else {
      do {
        syntaxNode();
        if (operation.targets.size() >= 8192)
          fail("partition list exceeds 8192 names", DiagnosticCode::ResourceLimit);
        operation.targets.push_back(namePart());
      } while (eat(","));
    }
    if (*kind == Kind::DiscardTablespace || *kind == Kind::ImportTablespace) expect("TABLESPACE");
    break;
  }
  operation.origin.end = previous().range.end;
  return true;
}

namespace {
struct IntegerValue {
  std::uint64_t magnitude = 0;
  bool negative = false;
};
std::optional<IntegerValue> integerValue(const ModelStatement &query, ExprId id) {
  IntegerValue number;
  const auto *value = &query.expressions.at(id);
  while (value->kind == ExprKind::Unary && value->operands.size() == 1 &&
         (value->value == "+" || value->value == "-")) {
    if (value->value == "-") number.negative = !number.negative;
    value = &query.expressions.at(value->operands.front());
  }
  if (value->kind == ExprKind::Boolean) {
    number.magnitude = value->value == "TRUE" ? 1 : 0;
  } else {
    if (value->kind != ExprKind::Number) return {};
    const auto end = value->value.data() + value->value.size();
    const auto read = std::from_chars(value->value.data(), end, number.magnitude);
    if (read.ec != std::errc{} || read.ptr != end) return {};
  }
  if (!number.magnitude) number.negative = false;
  return number;
}

bool fitsInteger(IntegerValue value, unsigned bits, bool unsignedColumn) {
  if (!bits) return true;
  if (unsignedColumn) {
    if (value.negative) return false;
    return bits >= 64 || value.magnitude < (std::uint64_t{1} << bits);
  }
  const auto limit = std::uint64_t{1} << (std::min(bits, 64u) - 1);
  return value.negative ? value.magnitude <= limit : value.magnitude < limit;
}

std::optional<int> compareRangeTuples(const ModelStatement &q, const std::vector<PartitionValue> &left,
                                      const std::vector<PartitionValue> &right) {
  for (std::size_t i = 0; i < left.size(); ++i) {
    if (left[i].maximum || right[i].maximum) {
      if (left[i].maximum && right[i].maximum) return 0;
      return left[i].maximum ? 1 : -1;
    }
    const auto a = integerValue(q, left[i].expression), b = integerValue(q, right[i].expression);
    if (a && b) {
      if (a->negative != b->negative) return a->negative ? -1 : 1;
      if (a->magnitude != b->magnitude) return (a->magnitude < b->magnitude) != a->negative ? -1 : 1;
      continue;
    }
    const auto &lhs = q.expressions.at(left[i].expression), &rhs = q.expressions.at(right[i].expression);
    // Equality of identical literals is stable. Ordering distinct strings
    // needs the deployed column collation and date conversion rules.
    if (lhs.kind != ExprKind::String || rhs.kind != ExprKind::String || lhs.value != rhs.value) return {};
  }
  return 0;
}

using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
bool supportedColumnListType(std::string_view type) {
  static const std::unordered_set<std::string> types = {
      "TINYINT", "SMALLINT", "MEDIUMINT", "INT", "INTEGER", "BIGINT", "BOOL", "BOOLEAN",
      "DATE", "DATETIME", "CHAR", "VARCHAR", "CHARACTER", "CHARACTER VARYING", "BINARY", "VARBINARY"};
  return types.count(asciiUpper(type));
}

class PartitionSemantics {
  Compilation &c;
  const ModelStatement &q;
  const ModelDdl &ddl;
  std::map<std::string, const Column *> declared;
  std::map<std::string, SourceRange> used;
  void report(SourceRange range, std::string message, DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
    c.report(code, range, std::move(message));
  }
  bool expression(ExprId root, bool constant) {
    static const std::unordered_set<std::string> functions = {
        "ABS", "CEIL", "CEILING", "DATEDIFF", "DAY", "DAYOFMONTH", "DAYOFWEEK", "DAYOFYEAR", "FLOOR",
        "HOUR", "MICROSECOND", "MINUTE", "MOD", "MONTH", "QUARTER", "SECOND", "TIME_TO_SEC", "TO_DAYS",
        "TO_SECONDS", "UNIX_TIMESTAMP", "WEEKDAY", "YEAR", "YEARWEEK"};
    std::vector<ExprId> pending{root};
    bool referencesColumn = false;
    while (!pending.empty()) {
      checkStop(c);
      const auto &e = q.expressions.at(pending.back());
      pending.pop_back();
      if (e.kind == ExprKind::Name && !constant && !e.name.empty()) {
        referencesColumn = true;
        used.try_emplace(asciiUpper(e.name.back()), e.origin);
        continue;
      }
      const bool arithmetic = (e.kind == ExprKind::Unary && (e.value == "+" || e.value == "-")) ||
          (e.kind == ExprKind::Binary && (e.value == "+" || e.value == "-" || e.value == "*" ||
                                         e.value == "DIV" || e.value == "%" || e.value == "MOD"));
      const bool literal = e.kind == ExprKind::Number || e.kind == ExprKind::String ||
          e.kind == ExprKind::Null || e.kind == ExprKind::Boolean || e.kind == ExprKind::TypedLiteral;
      const bool builtin = e.kind == ExprKind::Call && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && functions.count(asciiUpper(e.name.front())) &&
          !(asciiUpper(e.name.front()) == "UNIX_TIMESTAMP" && e.operands.empty());
      const bool extract = e.kind == ExprKind::Extract && e.value != "WEEK";
      if (literal || arithmetic || builtin || extract) {
        pending.insert(pending.end(), e.operands.begin(), e.operands.end());
      } else report(e.origin, constant ? "partition bounds require deterministic constant values" :
                                        "expression is not allowed in a MySQL partition key");
    }
    return referencesColumn;
  }
  const Column *column(std::string_view name) const {
    const auto found=declared.find(asciiUpper(name));
    return found == declared.end() ? nullptr : found->second;
  }
  static std::string typeName(const Column &definition) {
    return definition.type.name.size() == 1 ? asciiUpper(definition.type.name.front()) : std::string{};
  }
  void validateKeys() {
    using Kind = ConstraintKind;
    const auto isUnique = [](Kind kind) { return kind == Kind::PrimaryKey || kind == Kind::Unique; };
    const auto requireAll = [&](const std::set<std::string> &key, SourceRange range) {
      for (const auto &[name, origin] : used) {
        if (declared.count(name) && !key.count(name)) {
          report(range.end ? range : origin, "every unique key must contain the full partition column: " + name);
          return;
        }
      }
    };
    for (const auto &key : ddl.constraints) {
      checkStop(c);
      if (!isUnique(key.kind)) continue;
      std::set<std::string> names;
      for (const auto &name : key.columns) names.insert(asciiUpper(name));
      requireAll(names, key.origin);
    }
    for (const auto &entry : ddl.definitions)
      for (const auto &key : entry.constraints)
        if (isUnique(key.kind)) requireAll({asciiUpper(entry.name)}, key.origin);
    if (c.dialect != Dialect::MySQL) return;
    for (const auto &index : ddl.tableIndexes) {
      checkStop(c);
      if (!index.unique) continue;
      std::set<std::string> names;
      for (const auto &key : index.keys) {
        const auto &expr = q.expressions.at(key.expression);
        if (!key.prefixLength && expr.kind == ExprKind::Name && expr.name.size() == 1)
          names.insert(asciiUpper(expr.name.front()));
      }
      requireAll(names, index.origin);
    }
  }
  void validateBounds(const std::vector<PartitionDefinition<std::string>> &definitions, PartitionMethod method,
                      std::optional<bool> columnList, const std::vector<std::string> &layoutColumns) {
    const bool range = method == PartitionMethod::Range;
    const bool list = method == PartitionMethod::List;
    std::vector<SqlType> columns;
    for (const auto &name : layoutColumns) {
      const auto *entry = column(name);
      columns.push_back(entry ? resolveDeclaredType(entry->type, c.dialect, TypeUse::Declaration).type : SqlType{});
    }
    std::set<std::string> names;
    const auto checkName = [&](const auto &definition) {
      if (!names.insert(asciiUpper(definition.name)).second)
        report(definition.origin, "duplicate partition name: " + definition.name, DiagnosticCode::DuplicateAlias);
    };
    std::set<std::vector<std::string>> listValues;
    const std::vector<PartitionValue> *lastRange = nullptr;
    for (const auto &definition : definitions) {
      checkStop(c);
      checkName(definition);
      for (const auto &sub : definition.subpartitions) {
        checkStop(c);
        checkName(sub);
      }
      for (const auto &tuple : definition.values) {
        std::vector<std::string> listKey;
        for (std::size_t i = 0; i < tuple.size(); ++i) {
          const auto &part = tuple[i];
          if (part.maximum) continue;
          expression(part.expression, true);
          const auto &e = q.expressions.at(part.expression);
          const auto integer = integerValue(q, part.expression);
          const auto type = i < columns.size() ? columns[i] : SqlType{};
          const bool integerColumn = type.family == TypeFamily::Integer || type.family == TypeFamily::Boolean;
          if (range && e.kind == ExprKind::Null)
            report(part.origin, "RANGE does not allow NULL partition bounds");
          else if (integer) {
            const bool unsignedColumn = type.unsignedInteger.value_or(false);
            if (columnList == true && type.family != TypeFamily::Unknown && !integerColumn)
              report(part.origin, "partition bound must match the declared column type");
            else if (columnList && !fitsInteger(*integer, *columnList && integerColumn ? type.bits.value_or(64) : 64, unsignedColumn) &&
                     (!layoutColumns.empty() || integer->negative))
              report(part.origin, "partition bound is outside the integer key domain");
            listKey.push_back(std::string(integer->negative ? "-" : "+") + std::to_string(integer->magnitude));
          } else if (e.kind == ExprKind::Null) listKey.push_back("null");
          else if (e.kind == ExprKind::String) {
            if (columnList == false || integerColumn) report(part.origin, "numeric partition bound requires an integer");
            listKey.push_back("string:" + e.value);
          } else if (e.kind == ExprKind::Number && e.value.find_first_of(".eE") != std::string::npos) {
            report(part.origin, "partition bound requires an integer literal or a value of the partition column type");
          }
        }
        if (list && listKey.size() == tuple.size() && !listValues.insert(std::move(listKey)).second)
          report(definition.origin, "LIST partition value occurs more than once");
        if (range && lastRange) {
          const auto order = compareRangeTuples(q, *lastRange, tuple);
          if (order && *order >= 0) report(definition.origin, "RANGE partition bounds must strictly increase");
        }
        if (range) lastRange = &tuple;
      }
    }
  }
  void validateSubpartitions(const BasicTablePartition<std::string> &partition) {
    if (!partition.subpartition) return;
    const auto &layout = *partition.subpartition;
    std::size_t count = layout.count.value_or(0);
    for (const auto &definition : partition.definitions) {
      checkStop(c);
      if (!count) count = definition.subpartitions.size();
    }
    if (count && partition.definitions.size() > 8192 / count)
      report(layout.origin, "too many partitions, including subpartitions");
    const bool explicitLayout = std::any_of(partition.definitions.begin(), partition.definitions.end(),
        [](const auto &definition) { return !definition.subpartitions.empty(); });
    if (!explicitLayout) return;
    for (const auto &definition : partition.definitions) {
      checkStop(c);
      if (definition.subpartitions.size() != count)
        report(definition.origin, "every partition must define the same number of subpartitions");
    }
  }
  template <class ModelLayout, class SyntaxLayout>
  void validateKey(const ModelLayout &layout, const SyntaxLayout &syntax, bool columnList) {
    std::set<std::string> seen;
    for (std::size_t i = 0; i < layout.columns.size(); ++i) {
      checkStop(c);
      const auto &name = layout.columns[i];
      const auto origin = syntax.columns[i].range;
      const auto key = asciiUpper(name);
      if (!seen.insert(key).second) {
        report(origin, "partition column is repeated: " + name, DiagnosticCode::DuplicateAlias);
        continue;
      }
      used.try_emplace(key, origin);
      const auto *definition = column(name);
      if (!definition) continue;
      if (columnList && !supportedColumnListType(typeName(*definition)))
        report(origin, "column type is not supported in MySQL RANGE/LIST COLUMNS");
      if (!columnList && layout.method != PartitionMethod::Key) {
        const auto type = resolveDeclaredType(definition->type, c.dialect, TypeUse::Declaration).type;
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Integer && type.family != TypeFamily::Boolean)
          report(origin, "direct partition key must be an integer column");
      }
    }
    if (layout.keyExpression && !expression(layout.keyExpression, false))
      report(layout.origin, "partition key expression must reference a table column");
  }
public:
  PartitionSemantics(Compilation &context, const ModelStatement &query)
      : c(context), q(query), ddl(*query.ddl) {
    for (const auto &entry : ddl.definitions) declared.emplace(asciiUpper(entry.name), &entry);
  }
  void run(const BasicTablePartition<NamePart> &syntax, const TableDefinition *table) {
    const auto &partition = *ddl.partition;
    validateKey(partition, syntax, partition.columnList);
    if (partition.subpartition) validateKey(*partition.subpartition, *syntax.subpartition, false);
    if (q.kind == StatementKind::Create) {
      for (const auto &[name, origin] : used)
        if (!declared.count(name)) report(origin, "partition column is not declared: " + name, DiagnosticCode::UnknownColumn);
      if (c.options.extension != SqlExtension::PolarDbX) validateKeys();
    } else if (table && table->complete && table->arityKnown) {
      std::set<std::string> names;
      for (const auto &field : table->columns) names.insert(asciiUpper(field.name));
      for (const auto &action : ddl.actions) {
        checkStop(c);
        if (action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn ||
            action.kind == AlterKind::ChangeColumn)
          if (action.name) names.erase(asciiUpper(*action.name));
        if (action.kind == AlterKind::RenameColumn && action.newName)
          names.insert(asciiUpper(*action.newName));
        if ((action.kind == AlterKind::AddColumn || action.kind == AlterKind::ChangeColumn) && action.column)
          names.insert(asciiUpper(action.column->name));
      }
      for (const auto &[name, origin] : used)
        if (!names.count(name)) report(origin, "partition column is not in the altered table: " + name,
                                       DiagnosticCode::UnknownColumn);
    }
    validateBounds(partition.definitions, partition.method, partition.columnList, partition.columns);
    validateSubpartitions(partition);
  }
  void runAlter() {
    const auto &operation = *ddl.partitionOperation;
    validateBounds(operation.definitions, *operation.partitionMethod, {}, {});
  }
};
} // namespace

void validateTablePartition(Compilation &c, const ModelStatement &q,
                            const BasicTablePartition<NamePart> &syntax, const TableDefinition *table) {
  PartitionSemantics(c, q).run(syntax, table);
}
void validatePartitionAlterBounds(Compilation &c, const ModelStatement &q) {
  PartitionSemantics(c, q).runAlter();
}
} // namespace navidog::sql::compiler
