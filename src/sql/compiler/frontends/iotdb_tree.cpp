#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace navidog::sql::compiler {
namespace {
bool timeName(std::string_view name) {
  const auto key = asciiUpper(name);
  return key == "TIME" || key == "TIMESTAMP";
}
bool knownType(std::string_view value) {
  constexpr std::string_view types[]{"BOOLEAN", "INT32", "INT64", "FLOAT", "DOUBLE", "TEXT", "TIMESTAMP",
                                    "DATE", "BLOB", "STRING"};
  return std::find(std::begin(types), std::end(types), value) != std::end(types);
}
bool knownEncoding(std::string_view type, std::string_view encoding) {
  if (encoding == "PLAIN") return true;
  if (type == "BLOB") return false;
  if (type == "TEXT" || type == "STRING") return encoding == "DICTIONARY";
  if (encoding == "RLE") return true;
  if (type == "BOOLEAN") return false;
  return encoding == "TS_2DIFF" || encoding == "GORILLA" || encoding == "CHIMP" ||
         encoding == "SPRINTZ" || encoding == "RLBE" ||
         (encoding == "ZIGZAG" && (type == "INT32" || type == "INT64" || type == "DATE" || type == "TIMESTAMP"));
}
bool knownCompressor(std::string_view value) {
  constexpr std::string_view methods[]{"UNCOMPRESSED", "SNAPPY", "GZIP", "LZ4", "ZSTD", "LZMA2"};
  return std::find(std::begin(methods), std::end(methods), value) != std::end(methods);
}
bool isTimeName(const ModelExpression &value) {
  return value.kind == ExprKind::Name && value.name.size() == 1 &&
         (value.nameQuoted.empty() || !value.nameQuoted.front()) && timeName(value.name.front());
}
bool timeBound(const ModelStatement &query, ExprId id) {
  const auto &value = query.expressions.at(id);
  if (value.kind == ExprKind::Number || value.kind == ExprKind::TypedLiteral) return true;
  if (value.kind == ExprKind::Unary && (value.value == "+" || value.value == "-"))
    return timeBound(query, value.operands.front());
  if (value.kind == ExprKind::Call && value.name.size() == 1 && asciiUpper(value.name.front()) == "NOW")
    return value.operands.empty();
  return false;
}
bool atomicDeleteFilter(const ModelStatement &query, ExprId id) {
  const auto &value = query.expressions.at(id);
  if (value.kind != ExprKind::Binary || value.operands.size() != 2) return false;
  constexpr std::string_view operators[]{"=", "==", ">", ">=", "<", "<="};
  if (std::find(std::begin(operators), std::end(operators), value.value) == std::end(operators)) return false;
  const auto left = value.operands[0];
  const auto right = value.operands[1];
  return (isTimeName(query.expressions.at(left)) && timeBound(query, right)) ||
         (isTimeName(query.expressions.at(right)) && timeBound(query, left));
}
} // namespace

BasicIoTDbPath<NamePart> IoTDbTreeParser::path(bool allowWildcard, std::size_t minimumParts) {
  expect("ROOT");
  BasicIoTDbPath<NamePart> result;
  result.parts.push_back({context_.ast.intern("root"), false, previous().range});
  while (eat(".")) {
    if (result.parts.size() >= context_.options.limits.nesting)
      fail("IoTDB tree path exceeds the depth limit", DiagnosticCode::ResourceLimit);
    const auto begin = current().range.begin;
    std::string value;
    bool quoted = false;
    bool wildcard = false;
    bool recursive = false;
    if (allowWildcard && eat("*")) {
      wildcard = true;
      value = "*";
      if (at("*") && current().range.begin == previous().range.end) {
        take();
        value = "**";
        recursive = true;
      }
    }
    const auto kind = current().kind;
    if (!recursive && (kind == TokenKind::Word || kind == TokenKind::Identifier) &&
        (!wildcard || current().range.begin == previous().range.end)) {
      const auto token = take();
      quoted = token.kind == TokenKind::Identifier;
      if (quoted && wildcard) fail("a wildcard cannot be attached to a quoted IoTDB path segment");
      if (!quoted && timeName(token.value)) fail("quote TIME or TIMESTAMP when used as an IoTDB path segment");
      value += token.value;
    } else if (value.empty()) {
      fail("expected an IoTDB path segment");
    }
    if (allowWildcard && !recursive && !quoted && value != "*" && at("*") &&
        current().range.begin == previous().range.end) {
      take();
      value += '*';
      wildcard = true;
    }
    if (value.empty()) fail("an IoTDB path segment cannot be empty");
    const SourceRange origin{begin, previous().range.end};
    if (wildcard) result.wildcards.push_back(result.parts.size());
    else context_.identifierRanges.push_back(origin);
    result.parts.push_back({context_.ast.intern(value), quoted, origin});
  }
  if (result.parts.size() < minimumParts)
    fail("IoTDB path requires more components");
  return result;
}

TableSource IoTDbTreeParser::dialectRowSource() {
  noteReferencedName(NameCompletionKind::Relation);
  const auto begin = current().range.begin;
  auto source = path(true, 1);
  TableSource result;
  result.name = std::move(source.parts);
  result.iotDbWildcards = std::move(source.wildcards);
  result.range = {begin, previous().range.end};
  return result;
}

ExprId IoTDbTreeParser::specializedValue() {
  if (current().kind == TokenKind::IoTDbTreeDateTime) {
    const auto literal = take();
    Expr value{ExprKind::TypedLiteral, literal.range, literal.value, {}, {}};
    auto type = std::make_shared<BasicTypeSpec<QualifiedName>>();
    type->name.push_back({context_.ast.intern("TIMESTAMP"), false, literal.range});
    type->origin = literal.range;
    value.castType = std::move(type);
    return node(std::move(value));
  }
  if ((at("TIME") || at("TIMESTAMP")) && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    return node({ExprKind::Name, token.range, {}, {{context_.ast.intern("time"), false, token.range}}, {}});
  }
  if (!at("ROOT") || !at(".", 1)) return 0;
  const auto begin = current().range.begin;
  auto series = path(false, 2);
  return node({ExprKind::Name, {begin, previous().range.end}, {}, std::move(series.parts), {}});
}

void IoTDbTreeParser::selectBeforeQuantifier(SelectStatement &query) {
  query.iotDbRead.emplace();
  query.iotDbRead->last = eat("LAST");
}

std::uint64_t IoTDbTreeParser::unsignedInteger() {
  if (current().kind != TokenKind::Number) fail("IoTDB requires a nonnegative integer");
  const auto &value = current().value;
  std::uint64_t number = 0;
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
  if (error != std::errc{} || end != value.data() + value.size() ||
      number > std::uint64_t{std::numeric_limits<std::int64_t>::max()})
    fail("IoTDB integer is out of range");
  take();
  return number;
}

void IoTDbTreeParser::queryTail(SelectStatement &query) {
  if (!query.iotDbRead) return;
  auto &read = *query.iotDbRead;
  while (at("LIMIT") || at("OFFSET") || at("SLIMIT") || at("SOFFSET")) {
    const auto option = take();
    const auto word = asciiUpper(option.value);
    if ((word == "LIMIT" && query.limit.count) || (word == "OFFSET" && query.limit.offset) ||
        (word == "SLIMIT" && read.seriesLimit) || (word == "SOFFSET" && read.seriesOffset))
      fail("duplicate IoTDB pagination clause");
    const auto range = current().range;
    const auto number = unsignedInteger();
    if (word == "SLIMIT") read.seriesLimit = number;
    else if (word == "SOFFSET") read.seriesOffset = number;
    else {
      const auto value = node({ExprKind::Number, range, std::to_string(number), {}, {}});
      query.limit.syntax = LimitSyntax::LimitOffset;
      if (word == "LIMIT") query.limit.count = value;
      else query.limit.offset = value;
    }
  }
  if (eat("ALIGN")) {
    expect("BY");
    if (eat("DEVICE")) read.alignment = IoTDbTreeAlignment::Device;
    else {
      expect("TIME");
      read.alignment = IoTDbTreeAlignment::Time;
    }
  }
}

std::vector<std::pair<std::string, std::string>> IoTDbTreeParser::properties() {
  const auto literal = [&] {
    const auto kind = current().kind;
    if (kind != TokenKind::String && kind != TokenKind::Word && kind != TokenKind::Number)
      fail("expected an IoTDB tag or attribute value");
    return take().value;
  };
  std::vector<std::pair<std::string, std::string>> result;
  expect("(");
  do {
    if (result.size() >= context_.options.limits.columnsPerQuery)
      fail("IoTDB property count exceeds the limit", DiagnosticCode::ResourceLimit);
    auto name = literal();
    expect("=");
    result.emplace_back(std::move(name), literal());
  } while (eat(","));
  expect(")");
  return result;
}

BasicIoTDbMeasurement<NamePart> IoTDbTreeParser::measurement(NamePart name, bool aligned, std::size_t begin) {
  BasicIoTDbMeasurement<NamePart> result;
  result.name = std::move(name);
  if (eat("(")) {
    result.alias = namePart();
    expect(")");
  }
  if (!aligned) {
    eat("WITH");
    if (eat("DATATYPE")) expect("=");
  }
  if (current().kind != TokenKind::Word) fail("expected an IoTDB timeseries data type");
  result.type = asciiUpper(take().value);
  while (at("ENCODING") || at("COMPRESSOR") || at("COMPRESSION") ||
         (!aligned && at(",") && (at("ENCODING", 1) || at("COMPRESSOR", 1) || at("COMPRESSION", 1)))) {
    if (!aligned) eat(",");
    const bool encoding = eat("ENCODING");
    if (!encoding && !eat("COMPRESSOR")) expect("COMPRESSION");
    auto &option = encoding ? result.encoding : result.compressor;
    if (option) fail("duplicate IoTDB timeseries option");
    expect("=");
    if (current().kind != TokenKind::Word) fail("expected an IoTDB encoding or compressor");
    option = asciiUpper(take().value);
  }
  if (eat("TAGS")) result.tags = properties();
  if (eat("ATTRIBUTES")) result.attributes = properties();
  result.origin = {begin, previous().range.end};
  return result;
}

Statement IoTDbTreeParser::createTreeObject() {
  expect("CREATE");
  Statement query;
  query.kind = StatementKind::Create;
  auto &ddl = query.ddl.emplace();
  if (eat("DATABASE")) {
    ddl.object = ObjectKind::Database;
    ddl.name = path(false, 2).parts;
    return query;
  }
  const bool aligned = eat("ALIGNED");
  expect("TIMESERIES");
  ddl.object = ObjectKind::Timeseries;
  ddl.name = path(false, aligned ? 2 : 3).parts;
  auto &tree = ddl.iotDbTree.emplace();
  tree.aligned = aligned;
  if (!aligned) {
    tree.measurements.push_back(measurement(ddl.name.back(), false, ddl.name.back().range.begin));
    return query;
  }
  expect("(");
  do {
    if (tree.measurements.size() >= context_.options.limits.columnsPerQuery)
      fail("IoTDB aligned measurement count exceeds the limit", DiagnosticCode::ResourceLimit);
    const auto begin = current().range.begin;
    if (at("TIME") || at("TIMESTAMP")) fail("quote TIME or TIMESTAMP when used as a measurement name");
    tree.measurements.push_back(measurement(namePart(), true, begin));
  } while (eat(","));
  expect(")");
  return query;
}

Statement IoTDbTreeParser::insertTreeData() {
  expect("INSERT");
  expect("INTO");
  Statement query;
  query.kind = StatementKind::Insert;
  auto &target = query.target.emplace();
  target.range.begin = current().range.begin;
  target.name = path(false, 2).parts;
  target.range.end = previous().range.end;
  expect("(");
  do {
    if (query.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("IoTDB insert exceeds the measurement limit", DiagnosticCode::ResourceLimit);
    if (at("TIME") || at("TIMESTAMP")) {
      const auto token = take();
      query.columns.push_back({context_.ast.intern(token.value), false, token.range});
    } else query.columns.push_back(namePart());
  } while (eat(","));
  expect(")");
  query.iotDbAlignedWrite = eat("ALIGNED");
  expect("VALUES");
  writeValues(query, false, true);
  return query;
}

Statement IoTDbTreeParser::treePathCommand() {
  using Command = IoTDbTreeCommandKind;
  Statement query;
  auto command = std::make_shared<BasicIoTDbTreeCommand<NamePart>>();
  if (eat("SHOW")) {
    query.kind = StatementKind::Inspect;
    if (eat("DEVICES")) command->kind = Command::ShowDevices;
    else if (eat("DATABASES")) command->kind = Command::ShowDatabases;
    else {
      expect("TIMESERIES");
      command->kind = Command::ShowTimeseries;
    }
    if (at("ROOT")) command->paths.push_back(path(true, 1));
    if (command->kind == Command::ShowDevices && eat("WITH")) {
      expect("DATABASE");
      command->withDatabase = true;
    }
  } else {
    expect("DELETE");
    if (eat("TIMESERIES")) {
      query.kind = StatementKind::Drop;
      query.ddl.emplace().object = ObjectKind::Timeseries;
      command->kind = Command::DeleteTimeseries;
    } else if (eat("DATABASE")) {
      query.kind = StatementKind::Drop;
      query.ddl.emplace().object = ObjectKind::Database;
      command->kind = Command::DeleteDatabases;
    } else {
      expect("FROM");
      query.kind = StatementKind::Delete;
      command->kind = Command::DeleteData;
    }
    do {
      if (command->paths.size() >= context_.options.limits.columnsPerQuery)
        fail("IoTDB path count exceeds the limit", DiagnosticCode::ResourceLimit);
      command->paths.push_back(path(true, 2));
    } while (eat(","));
    if (query.ddl) {
      query.ddl->name = command->paths.front().parts;
      for (const auto &written : command->paths) query.ddl->names.push_back(written.parts);
    }
    if (command->kind == Command::DeleteData && eat("WHERE")) {
      query.where = expression();
      requireScalar(query.where);
    }
  }
  query.iotDbCommand = std::move(command);
  return query;
}

std::optional<Statement> IoTDbTreeParser::dialectStatement() {
  if (at("CREATE")) return createTreeObject();
  if (at("INSERT")) return insertTreeData();
  if (at("SHOW") || at("DELETE")) return treePathCommand();
  return std::nullopt;
}

void IoTDbTreeParser::validateDialectStatement(const Statement &query) {
  if (query.kind == StatementKind::Select) {
    if (query.tables.empty() || !query.ctes.empty() || query.setOperation || query.valuesQuery || query.distinct ||
        std::any_of(query.tables.begin(), query.tables.end(), [&](const auto &table) {
          return table.name.empty() || table.name.front().quoted || table.alias ||
              context_.ast.identifier(table.name.front().identifier) != "root";
        }) ||
        std::any_of(query.relations.begin(), query.relations.end(), [](const auto &relation) {
          return relation.left && !relation.comma;
        }))
      fail("IoTDB tree SELECT requires a device path list and does not accept relational joins or CTEs",
           DiagnosticCode::UnsupportedSyntax);
    return;
  }
  if (query.iotDbCommand || query.kind == StatementKind::Insert ||
      (query.kind == StatementKind::Create && query.ddl &&
       (query.ddl->object == ObjectKind::Database || query.ddl->iotDbTree)))
    return;
  fail("this statement is not supported by the IoTDB tree frontend", DiagnosticCode::UnsupportedSyntax);
}

void validateIoTDbTree(Compilation &c, const Statement &syntax, const ModelStatement &query) {
  if (query.iotDbRead) {
    if (query.iotDbRead->seriesLimit == 0)
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "IoTDB SLIMIT must be greater than zero");
    if (query.limit && query.expressions.at(query.limit).value == "0")
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.limit).origin,
               "IoTDB LIMIT must be greater than zero");
    for (const auto &value : query.expressions) {
      if (value.kind == ExprKind::Name && value.name.size() > 1 && value.name.front() == "root" &&
          !value.nameQuoted.front())
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "IoTDB SELECT expressions require measurement paths relative to FROM");
    }
  }
  if (query.ddl && query.ddl->iotDbTree) {
    std::set<std::string> names;
    for (const auto &item : query.ddl->iotDbTree->measurements) {
      checkStop(c);
      if (!names.insert(item.name).second || (item.alias && !names.insert(*item.alias).second))
        c.report(DiagnosticCode::InvalidQueryShape, item.origin, "duplicate IoTDB measurement name or alias");
      if (!knownType(item.type))
        c.report(DiagnosticCode::InvalidQueryShape, item.origin, "unsupported IoTDB timeseries data type");
      else if (item.encoding && !knownEncoding(item.type, *item.encoding))
        c.report(DiagnosticCode::InvalidQueryShape, item.origin, "IoTDB encoding is incompatible with the measurement type");
      if (item.compressor && !knownCompressor(*item.compressor))
        c.report(DiagnosticCode::InvalidQueryShape, item.origin, "unknown IoTDB compression method");
      std::set<std::string> properties;
      for (const auto *group : {&item.tags, &item.attributes})
        for (const auto &[key, value] : *group)
          if (!properties.insert(key).second)
            c.report(DiagnosticCode::InvalidQueryShape, item.origin, "duplicate IoTDB tag or attribute key: " + key);
    }
  }
  if (query.kind == StatementKind::Insert) {
    std::set<std::string_view> names;
    bool hasTime = false;
    for (const auto &column : syntax.columns) {
      checkStop(c);
      const auto &name = c.ast.identifier(column.identifier);
      const bool time = !column.quoted && timeName(name);
      hasTime |= time;
      if (!names.insert(time ? std::string_view{} : name).second)
        c.report(DiagnosticCode::InvalidQueryShape, column.range, "duplicate IoTDB insertion measurement or timestamp");
    }
    if (query.rows.size() > 1 && !hasTime)
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "IoTDB multi-row inserts require a timestamp column");
    if (query.columns.size() == (hasTime ? 1u : 0u))
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "IoTDB insertion requires at least one measurement");
  }
  if (query.iotDbCommand && query.iotDbCommand->kind == IoTDbTreeCommandKind::DeleteData && query.where) {
    const auto &filter = query.expressions.at(query.where);
    const bool valid = atomicDeleteFilter(query, query.where) ||
        (filter.kind == ExprKind::Binary && filter.value == "AND" && filter.operands.size() == 2 &&
         atomicDeleteFilter(query, filter.operands[0]) && atomicDeleteFilter(query, filter.operands[1]));
    if (!valid)
      c.report(DiagnosticCode::InvalidQueryShape, filter.origin, "IoTDB DELETE supports a time comparison or two time comparisons joined by AND");
  }
}
} // namespace navidog::sql::compiler
