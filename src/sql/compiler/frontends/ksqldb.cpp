#include "frontends.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace quesail::sql::compiler {
namespace {

std::optional<std::uint64_t> positiveInteger(std::string_view raw) {
  std::uint64_t value = 0;
  const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size() || value == 0) return {};
  return value;
}

constexpr std::uint64_t millisecondsPerUnit[]{1, 1000, 60'000, 3'600'000, 86'400'000};

std::optional<std::uint64_t> milliseconds(const KsqlDuration &duration) {
  const auto multiplier = millisecondsPerUnit[static_cast<std::size_t>(duration.unit)];
  if (duration.value > std::numeric_limits<std::int64_t>::max() / multiplier) return {};
  return duration.value * multiplier;
}

bool nativeTypeName(const BasicTypeSpec<std::vector<std::string>> &type, std::string_view name) {
  return type.name.size() == 1 && asciiUpper(type.name.front()) == name;
}

bool headerListType(const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.arrayDimensions != 1 || !type.structured || type.structured->kind != StructuredTypeKind::Row)
    return false;
  const auto &fields = *type.structured;
  return fields.fields.size() == 2 && fields.names.size() == 2 &&
         fields.names.front() == std::vector<std::string>{"KEY"} &&
         fields.names.back() == std::vector<std::string>{"VALUE"} &&
         (nativeTypeName(fields.fields.front(), "STRING") || nativeTypeName(fields.fields.front(), "VARCHAR")) &&
         nativeTypeName(fields.fields.back(), "BYTES") &&
         !fields.fields.front().arrayDimensions && !fields.fields.back().arrayDimensions;
}

void validateSource(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  const auto &ddl = *statement.ddl;
  const auto &source = *ddl.ksqlSource;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (const auto definition = catalog.findTable(statement.context, ddl.name); definition && definition->ksqlSource) {
    if (definition->ksqlSource->kind != source.kind)
      report(source.origin, "ksqlDB object has a different source kind");
    if (statement.kind == StatementKind::Drop && source.deleteTopic && definition->ksqlSource->readOnly)
      report(source.origin, "ksqlDB SOURCE streams and tables are read-only");
  }
  if (statement.kind == StatementKind::Alter) {
    const auto target = catalog.findTable(statement.context, ddl.name);
    if (!target && catalog.tableLookupComplete(statement.context, ddl.name))
      c.report(DiagnosticCode::UnknownTable, source.origin, "ksqlDB source to alter does not exist");
    if (target && target->ksqlSource && target->ksqlSource->derived)
      report(source.origin, "ksqlDB ALTER cannot add columns to a source created by AS SELECT");
    for (const auto &action : ddl.actions) {
      if (!action.column) continue;
      const auto &name = action.column->name;
      if (name == "ROWTIME" || name == "ROWPARTITION" || name == "ROWOFFSET")
        report(action.column->origin, "ksqlDB pseudo-columns cannot be declared");
    }
  }
  if (statement.kind != StatementKind::Create) return;
  if (source.readOnly && statement.source)
    report(source.origin, "ksqlDB SOURCE objects must read their existing Kafka topic");
  const auto property = [&](std::string_view name) -> const KsqlProperty * {
    const auto found = std::find_if(source.properties.begin(), source.properties.end(),
        [&](const auto &item) { return item.name == name; });
    return found == source.properties.end() ? nullptr : &*found;
  };
  if (!statement.source && !property("KAFKA_TOPIC"))
    report(source.origin, "ksqlDB source definitions require KAFKA_TOPIC");
  if (const auto *topic = property("KAFKA_TOPIC"); topic &&
      (topic->valueKind != TokenKind::String || topic->value.empty()))
    report(topic->valueOrigin, "ksqlDB KAFKA_TOPIC requires a nonempty string");
  if (const auto *format = property("FORMAT"); format && (property("KEY_FORMAT") || property("VALUE_FORMAT")))
    report(format->origin, "ksqlDB FORMAT cannot be combined with KEY_FORMAT or VALUE_FORMAT");

  for (const auto &item : source.properties) {
    checkStop(c);
    if (item.name != "PARTITIONS" && item.name != "REPLICAS" &&
        item.name != "KEY_SCHEMA_ID" && item.name != "VALUE_SCHEMA_ID") continue;
    const auto limit = item.name == "REPLICAS" ? 32767ULL : 2147483647ULL;
    const auto numeric = positiveInteger(item.value);
    if (item.valueKind != TokenKind::Number || !numeric || *numeric > limit)
      report(item.valueOrigin, "ksqlDB " + item.name + " requires a positive integer in range");
  }

  std::size_t keys = 0;
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    const auto role = column.ksqlColumn ? column.ksqlColumn->role : KsqlColumnRole::Value;
    if (role == KsqlColumnRole::PrimaryKey || role == KsqlColumnRole::Key) ++keys;
    if ((role == KsqlColumnRole::PrimaryKey && source.kind != KsqlSourceKind::Table) ||
        (role == KsqlColumnRole::Key && source.kind != KsqlSourceKind::Stream))
      report(column.ksqlColumn->origin, "ksqlDB stream keys use KEY and table keys use PRIMARY KEY");
    if ((role == KsqlColumnRole::Header &&
         (!nativeTypeName(column.type, "BYTES") || column.type.arrayDimensions)) ||
        (role == KsqlColumnRole::Headers && !headerListType(column.type)))
      report(column.ksqlColumn->origin, "ksqlDB header column type does not match the header role");
    if (column.name == "ROWTIME" || column.name == "ROWPARTITION" || column.name == "ROWOFFSET")
      report(column.origin, "ksqlDB pseudo-columns are supplied by the source and cannot be declared");
  }
  if (!statement.source && source.kind == KsqlSourceKind::Table && !keys && !property("KEY_SCHEMA_ID"))
    report(source.origin, "ksqlDB table requires a PRIMARY KEY or a registered key schema ID");
  const auto *keyFormat = property("KEY_FORMAT");
  if (!keyFormat) keyFormat = property("FORMAT");
  if (statement.source && keyFormat && asciiUpper(keyFormat->value) != "NONE") {
    const auto &query = c.model.at(statement.source - 1);
    if (query.ksqlQuery && query.ksqlQuery->partition) {
      const auto &keys = query.ksqlQuery->partition->keys;
      if (keys.size() == 1 && query.expressions.at(keys.front()).kind == ExprKind::Null)
        report(keyFormat->origin, "ksqlDB PARTITION BY NULL cannot use a key format that encodes keys");
    }
  }
  if (keyFormat && asciiUpper(keyFormat->value) == "NONE" && keys)
    report(keyFormat->origin, "ksqlDB NONE key format cannot encode declared key columns");

  const auto *timestamp = property("TIMESTAMP");
  const auto *format = property("TIMESTAMP_FORMAT");
  if (format && !timestamp) report(format->origin, "ksqlDB TIMESTAMP_FORMAT requires a TIMESTAMP column");
  if (timestamp && timestamp->valueKind != TokenKind::String)
    report(timestamp->valueOrigin, "ksqlDB TIMESTAMP requires a column name string");
  if (!statement.source && timestamp && timestamp->valueKind == TokenKind::String && !ddl.definitions.empty()) {
    const auto found = std::find_if(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &column) {
      return column.name == timestamp->value;
    });
    if (found != ddl.definitions.end() && format &&
        !nativeTypeName(found->type, "STRING") && !nativeTypeName(found->type, "VARCHAR"))
      report(timestamp->valueOrigin, "ksqlDB TIMESTAMP_FORMAT requires a character column");
  }
}

void validateJoins(Compilation &c, const ModelStatement &query) {
  std::vector<std::optional<KsqlSourceKind>> kinds(query.relations.size());
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  for (std::size_t index = 0; index < query.relations.size(); ++index) {
    checkStop(c);
    const auto &relation = query.relations[index];
    if (!relation.left) {
      if (relation.table < query.tables.size()) {
        const auto &definition = query.tables[relation.table].definition;
        if (definition && definition->ksqlSource) kinds[index] = definition->ksqlSource->kind;
      }
      continue;
    }
    const auto &rightRelation = query.relations.at(relation.right - 1);
    const auto range = relation.ksqlJoinWindow ? relation.ksqlJoinWindow->origin :
        rightRelation.table < query.tables.size() ? query.tables[rightRelation.table].sourceNameOrigin : query.origin;
    if (relation.condition) {
      const auto &condition = query.expressions.at(relation.condition);
      if (condition.kind != ExprKind::Binary || condition.value != "=") {
        report(condition.origin, "ksqlDB JOIN ON requires a single equality condition");
      } else if (!rightRelation.left && rightRelation.table < query.tables.size()) {
        const auto &first = query.expressions.at(condition.operands.front());
        const auto &second = query.expressions.at(condition.operands.back());
        if (first.kind == ExprKind::Name && second.kind == ExprKind::Name && first.binding &&
            second.binding && first.binding->scope == query.id && second.binding->scope == query.id &&
            ((first.binding->table == rightRelation.table) == (second.binding->table == rightRelation.table)))
          report(condition.origin, "ksqlDB JOIN ON must compare the new source with a preceding source");
        const auto &definition = query.tables[rightRelation.table].definition;
        if (definition && definition->ksqlSource && definition->ksqlSource->kind == KsqlSourceKind::Table &&
            definition->primaryKey.size() == 1) {
          for (const auto id : condition.operands) {
            const auto &operand = query.expressions.at(id);
            const auto &binding = operand.binding;
            if (operand.kind == ExprKind::Name && binding && binding->scope == query.id &&
                binding->table == rightRelation.table && binding->column < definition->columns.size() &&
                definition->columns[binding->column].name != definition->primaryKey.front())
              report(operand.origin, "ksqlDB joins must use the right table's primary key");
          }
        }
      }
    }
    if (relation.ksqlJoinWindow) {
      const auto &window = *relation.ksqlJoinWindow;
      const auto before = milliseconds(window.before);
      const auto after = milliseconds(window.after);
      if (!before || !after || *before > std::numeric_limits<std::int64_t>::max() - *after)
        report(window.origin, "ksqlDB join window duration is outside its valid range");
      if (window.grace && !milliseconds(*window.grace))
        report(window.grace->origin, "ksqlDB join window grace period is outside its valid range");
    }
    const auto left = kinds.at(relation.left - 1), right = kinds.at(relation.right - 1);
    if (!left || !right) continue;
    if (*left == KsqlSourceKind::Stream && *right == KsqlSourceKind::Stream) {
      if (!relation.ksqlJoinWindow) report(range, "ksqlDB stream-stream joins require WITHIN");
      kinds[index] = KsqlSourceKind::Stream;
    } else {
      if (relation.ksqlJoinWindow) report(range, "ksqlDB WITHIN applies only to stream-stream joins");
      if (*left == KsqlSourceKind::Stream && *right == KsqlSourceKind::Table) {
        if (relation.join == JoinKind::Right || relation.join == JoinKind::Full)
          report(range, "ksqlDB stream-table joins require INNER or LEFT JOIN");
        kinds[index] = KsqlSourceKind::Stream;
      } else if (*left == KsqlSourceKind::Table && *right == KsqlSourceKind::Table) {
        kinds[index] = KsqlSourceKind::Table;
        const auto &leftRelation = query.relations.at(relation.left - 1);
        if (relation.join == JoinKind::Full && relation.condition && !leftRelation.left) {
          const auto &definition = query.tables.at(leftRelation.table).definition;
          const auto &condition = query.expressions.at(relation.condition);
          if (definition && definition->primaryKey.size() == 1 && condition.kind == ExprKind::Binary &&
              condition.value == "=") {
            for (const auto id : condition.operands) {
              const auto &operand = query.expressions.at(id);
              const auto &binding = operand.binding;
              if (operand.kind == ExprKind::Name && binding && binding->scope == query.id &&
                  binding->table == leftRelation.table && binding->column < definition->columns.size() &&
                  definition->columns[binding->column].name != definition->primaryKey.front())
                report(operand.origin, "ksqlDB foreign-key table joins do not support FULL OUTER JOIN");
            }
          }
        }
      } else {
        report(range, "ksqlDB stream-table joins require the stream on the left");
      }
    }
  }
}

} // namespace

Parser::DmlGrammar KsqlDbParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.leadingWith = false;
  grammar.defaultValues = false;
  grammar.defaultExpression = false;
  grammar.multiValues = false;
  grammar.naturalUsing = false;
  return grammar;
}

std::optional<Statement> KsqlDbParser::dialectStatement() {
  if (at("CREATE") || at("DROP")) return sourceStatement(at("DROP"));
  if (at("ALTER") && (at("TABLE", 1) || at("STREAM", 1))) return alterSource();
  return {};
}

Statement KsqlDbParser::sourceStatement(bool drop) {
  Statement statement;
  const auto begin = take().range.begin;
  statement.kind = drop ? StatementKind::Drop : StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  auto &source = ddl.ksqlSource.emplace();
  if (!drop && eat("OR")) {
    expect("REPLACE");
    ddl.orReplace = true;
  }
  source.readOnly = !drop && eat("SOURCE");
  if (eat("STREAM")) source.kind = KsqlSourceKind::Stream;
  else {
    expect("TABLE");
    source.kind = KsqlSourceKind::Table;
  }
  if (drop) ifExists(ddl);
  else ifNotExists(ddl);
  ddl.name.push_back(namePart());
  if (drop) {
    if (eat("DELETE")) {
      expect("TOPIC");
      source.deleteTopic = true;
    }
  } else {
    if (eat("(")) {
      do {
        if (ddl.definitions.size() >= context_.options.limits.columnsPerQuery)
          fail("ksqlDB source column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
        ddl.definitions.push_back(sourceColumn());
      } while (eat(","));
      expect(")");
      BasicConstraint<NamePart, QualifiedName> primary;
      primary.kind = ConstraintKind::PrimaryKey;
      for (const auto &column : ddl.definitions) {
        if (column.ksqlColumn->role != KsqlColumnRole::PrimaryKey) continue;
        if (primary.columns.empty()) primary.origin.begin = column.ksqlColumn->origin.begin;
        primary.origin.end = column.ksqlColumn->origin.end;
        primary.columns.push_back(column.name);
      }
      if (!primary.columns.empty()) ddl.constraints.push_back(std::move(primary));
    }
    if (eat("WITH")) source.properties = sourceProperties();
    if (eat("AS")) {
      if (!ddl.definitions.empty() || source.readOnly)
        fail("ksqlDB AS SELECT cannot be combined with a column declaration or SOURCE");
      if (!at("SELECT")) fail("ksqlDB AS requires SELECT");
      statement.source = storeQuery(select(false, true));
    }
  }
  source.origin = {begin, previous().range.end};
  return statement;
}

Statement KsqlDbParser::alterSource() {
  Statement statement;
  statement.kind = StatementKind::Alter;
  const auto begin = take().range.begin;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  auto &source = ddl.ksqlSource.emplace();
  if (!eat("STREAM")) {
    expect("TABLE");
    source.kind = KsqlSourceKind::Table;
  }
  ddl.name.push_back(namePart());
  do {
    const auto start = current().range.begin;
    expect("ADD");
    eat("COLUMN");
    if (ddl.actions.size() >= context_.options.limits.columnsPerQuery)
      fail("ksqlDB ALTER column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    auto &add = ddl.actions.emplace_back();
    add.kind = AlterKind::AddColumn;
    auto &column = add.column.emplace();
    column.name = namePart();
    column.type = typeSpec();
    column.origin = {column.name.range.begin, previous().range.end};
    add.origin = {start, previous().range.end};
  } while (eat(","));
  source.origin = {begin, previous().range.end};
  return statement;
}

BasicColumnSpec<NamePart, QualifiedName> KsqlDbParser::sourceColumn() {
  BasicColumnSpec<NamePart, QualifiedName> column;
  column.name = namePart();
  column.origin.begin = column.name.range.begin;
  column.type = typeSpec();
  auto &role = column.ksqlColumn.emplace();
  role.origin.begin = current().range.begin;
  if (eat("PRIMARY")) {
    expect("KEY");
    role.role = KsqlColumnRole::PrimaryKey;
    column.nullable = false;
  } else if (eat("KEY")) {
    role.role = KsqlColumnRole::Key;
  } else if (eat("HEADERS")) {
    role.role = KsqlColumnRole::Headers;
  } else if (eat("HEADER")) {
    role.role = KsqlColumnRole::Header;
    expect("(");
    if (current().kind != TokenKind::String) fail("ksqlDB HEADER requires a Kafka header name");
    role.header = take().value;
    expect(")");
  }
  column.origin.end = previous().range.end;
  role.origin.end = column.origin.end;
  if (role.role == KsqlColumnRole::Value) role.origin = column.origin;
  return column;
}

std::vector<KsqlProperty> KsqlDbParser::sourceProperties() {
  std::vector<KsqlProperty> properties;
  std::set<std::string> names;
  expect("(");
  do {
    if (properties.size() >= context_.options.limits.columnsPerQuery)
      fail("ksqlDB source property count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    const auto begin = current().range.begin;
    const auto property = current().kind == TokenKind::String ? take().value : context_.ast.identifier(namePart().identifier);
    const auto name = asciiUpper(property);
    if (!names.insert(name).second) fail("duplicate ksqlDB source property");
    expect("=");
    const auto &token = current();
    if (token.kind != TokenKind::String && token.kind != TokenKind::Number &&
        !at("TRUE") && !at("FALSE") && !at("NULL"))
      fail("ksqlDB source properties require literal values");
    auto value = take();
    properties.push_back({name, value.kind, std::move(value.value), {begin, value.range.end}, value.range});
  } while (eat(","));
  expect(")");
  return properties;
}

bool KsqlDbParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("<") || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (name != "ARRAY" && name != "MAP" && name != "STRUCT") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("ksqlDB type nesting exceeds the analysis limit", DiagnosticCode::ResourceLimit);
  ++depth_;
  struct LeaveDepth {
    std::size_t &depth;
    ~LeaveDepth() { --depth; }
  } leave{depth_};
  expect("<");
  if (name == "ARRAY") {
    const auto begin = type.origin.begin;
    type = typeSpec();
    expect(">");
    type.origin.begin = begin;
    ++type.arrayDimensions;
    return true;
  }
  auto fields = std::make_shared<BasicTypeSpec<QualifiedName>::Structured>();
  fields->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  if (name == "MAP") {
    fields->fields.push_back(typeSpec());
    expect(",");
    fields->fields.push_back(typeSpec());
  } else if (!at(">")) {
    std::set<std::string> names;
    do {
      if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("ksqlDB STRUCT field count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      const auto field = namePart();
      const auto key = canonicalIdentifier(context_.dialect, context_.ast.identifier(field.identifier), field.quoted);
      if (!names.insert(key).second) fail("duplicate ksqlDB STRUCT field");
      fields->names.push_back({field});
      fields->fields.push_back(typeSpec());
    } while (eat(","));
  }
  expect(">");
  type.structured = std::move(fields);
  return true;
}

void KsqlDbParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  while (eat("ARRAY")) {
    if (++type.arrayDimensions > 32)
      fail("ksqlDB ARRAY dimensions exceed the analysis limit", DiagnosticCode::ResourceLimit);
    type.origin.end = previous().range.end;
  }
}

void KsqlDbParser::selectBeforeQuantifier(SelectStatement &) {
  if (at("DISTINCT") || at("ALL")) fail("ksqlDB SELECT does not accept a projection quantifier");
}

bool KsqlDbParser::contextualIdentifier(std::string_view word) const {
  constexpr std::string_view names[]{"KEY", "VALUE", "IF", "TIME", "INTERVAL", "ESCAPE",
      "PARTITION", "SET", "ADD", "ALTER", "COLUMN", "FUNCTION", "TYPE", "SCHEMA", "REPLACE"};
  const auto name = asciiUpper(word);
  return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool KsqlDbParser::customAliasBoundary() const {
  return at("WITHIN") || at("PARTITION") || (at("EMIT") && (at("CHANGES", 1) || at("FINAL", 1)));
}

KsqlDuration KsqlDbParser::duration() {
  const auto begin = current().range.begin;
  const auto amount = ddlUnsignedInteger();
  KsqlTimeUnit unit;
  if (eat("MILLISECOND") || eat("MILLISECONDS")) unit = KsqlTimeUnit::Millisecond;
  else if (eat("SECOND") || eat("SECONDS")) unit = KsqlTimeUnit::Second;
  else if (eat("MINUTE") || eat("MINUTES")) unit = KsqlTimeUnit::Minute;
  else if (eat("HOUR") || eat("HOURS")) unit = KsqlTimeUnit::Hour;
  else if (eat("DAY") || eat("DAYS")) unit = KsqlTimeUnit::Day;
  else fail("ksqlDB window requires a duration unit");
  return {amount, unit, {begin, previous().range.end}};
}

void KsqlDbParser::afterSelectFrom(SelectStatement &query) {
  if (!eat("WINDOW")) return;
  query.ksqlQuery.emplace();
  auto &window = query.ksqlQuery->window.emplace();
  window.origin.begin = previous().range.begin;
  if (!at("TUMBLING") && !at("HOPPING") && !at("SESSION")) {
    const auto name = namePart();
    window.name = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
  }
  if (eat("TUMBLING")) window.kind = KsqlWindowKind::Tumbling;
  else if (eat("HOPPING")) window.kind = KsqlWindowKind::Hopping;
  else {
    expect("SESSION");
    window.kind = KsqlWindowKind::Session;
  }
  expect("(");
  if (window.kind != KsqlWindowKind::Session) expect("SIZE");
  window.size = duration();
  if (window.kind == KsqlWindowKind::Hopping) {
    expect(",");
    expect("ADVANCE");
    expect("BY");
    window.advance = duration();
  }
  if (eat(",")) {
    if (eat("RETENTION")) {
      window.retention = duration();
      if (eat(",")) {
        expect("GRACE");
        expect("PERIOD");
        window.grace = duration();
      }
    } else {
      expect("GRACE");
      expect("PERIOD");
      window.grace = duration();
    }
  }
  expect(")");
  window.origin.end = previous().range.end;
}

void KsqlDbParser::beforeJoinCondition(Relation &relation) {
  if (relation.join == JoinKind::Cross || relation.natural || relation.comma || relation.lateral)
    fail("ksqlDB requires an INNER or OUTER join with ON");
  if (eat("WITHIN")) {
    KsqlJoinWindow window;
    window.origin.begin = previous().range.begin;
    if (eat("(")) {
      window.asymmetric = true;
      window.before = duration();
      expect(",");
      window.after = duration();
      expect(")");
    } else {
      window.before = duration();
      window.after = window.before;
    }
    if (eat("GRACE")) {
      expect("PERIOD");
      window.grace = duration();
    }
    window.origin.end = previous().range.end;
    relation.ksqlJoinWindow = std::make_shared<const KsqlJoinWindow>(std::move(window));
  }
  if (!at("ON")) fail("ksqlDB JOIN requires ON");
}

void KsqlDbParser::beforeSelectHaving(SelectStatement &query) {
  if (!eat("PARTITION")) return;
  const auto begin = previous().range.begin;
  expect("BY");
  if (!query.ksqlQuery) query.ksqlQuery.emplace();
  auto &partition = query.ksqlQuery->partition.emplace();
  const bool wrapped = at("(") && (at(")", 1) || !at("SELECT", 1));
  bool list = false;
  if (wrapped) {
    // Only a pair enclosing a complete key list owns the commas. Parentheses
    // on the first input can instead belong to its own scalar expression.
    std::size_t nesting = 0;
    for (auto i = std::size_t{0}; cursor_ + i < tokens_.size(); ++i) {
      if ((i & 255u) == 0) checkStop(context_);
      if (at("(", i)) ++nesting;
      else if (at(")", i) && --nesting == 0) {
        list = at("HAVING", i + 1) || at("EMIT", i + 1) || at("LIMIT", i + 1) ||
               at(";", i + 1) || at(")", i + 1) || cursor_ + i + 1 == tokens_.size() - 1;
        break;
      }
    }
  }
  if (list) expect("(");
  if (!list || !at(")")) {
    do {
      if (partition.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("ksqlDB partition key count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      const auto key = expression();
      requireScalar(key);
      partition.keys.push_back(key);
    } while (eat(","));
  }
  if (list) expect(")");
  partition.origin = {begin, previous().range.end};
}

void KsqlDbParser::queryTail(SelectStatement &query) {
  if (query.setOperation || !query.orderBy.empty()) fail("ksqlDB does not accept set queries or ORDER BY");
  if (eat("EMIT")) {
    if (!query.ksqlQuery) query.ksqlQuery.emplace();
    auto &output = *query.ksqlQuery;
    output.emitOrigin.begin = previous().range.begin;
    if (eat("CHANGES")) output.emission = KsqlEmitMode::Changes;
    else {
      expect("FINAL");
      output.emission = KsqlEmitMode::Final;
    }
    output.emitOrigin.end = previous().range.end;
  }
  if (eat("LIMIT")) {
    query.limit.syntax = LimitSyntax::LimitOffset;
    query.limit.count = limitValue();
  }
}

void KsqlDbParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Select && statement.kind != StatementKind::Insert &&
      !(statement.ddl && statement.ddl->ksqlSource))
    fail("this statement is outside the ksqlDB streaming SQL grammar", DiagnosticCode::UnsupportedSyntax);
}

void validateKsqlDb(Compilation &c, QueryId root, const ScriptContext &catalog) {
  const auto &statement = c.model.at(root - 1);
  if (statement.ddl && statement.ddl->ksqlSource) validateSource(c, statement, catalog);
  if (statement.kind == StatementKind::Insert && statement.target) {
    const auto &table = *statement.target;
    if (table.definition && table.definition->ksqlSource && table.definition->ksqlSource->readOnly)
      c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin, "ksqlDB SOURCE objects cannot receive INSERT");
  }
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    if (query.kind != StatementKind::Select) continue;
    const auto report = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    for (const auto &table : query.tables) {
      if (table.query || table.name.size() != 1)
        report(table.sourceNameOrigin, "ksqlDB FROM requires an unqualified Kafka source name");
    }
    validateJoins(c, query);
    if (!query.ksqlQuery) continue;
    const auto &stream = *query.ksqlQuery;
    if (stream.partition && stream.partition->keys.empty())
      report(stream.partition->origin, "ksqlDB PARTITION BY requires at least one expression");
    if (stream.emission == KsqlEmitMode::Final && !stream.window)
      report(stream.emitOrigin, "ksqlDB EMIT FINAL requires a windowed aggregate");
    if (!stream.window) continue;
    const auto &window = *stream.window;
    if (query.groupBy.empty()) {
      report(window.origin, "ksqlDB windowed queries require GROUP BY");
    } else if (const auto features = inspectQueryFeatures(query, c.dialect,
                                                         std::min<std::size_t>(c.options.limits.nodes, 250000) * 4,
                                                         c.options.shouldStop);
               features && !features->aggregate && !features->uncertainRoutine) {
      report(window.origin, "ksqlDB windowed queries require an aggregate");
    }
    const auto size = milliseconds(window.size);
    const auto advance = window.advance ? milliseconds(*window.advance) : std::optional<std::uint64_t>{};
    const auto retention = window.retention ? milliseconds(*window.retention) : std::optional<std::uint64_t>{};
    const auto grace = window.grace ? milliseconds(*window.grace) : std::optional<std::uint64_t>{};
    if (!size || !*size) report(window.size.origin, "ksqlDB window size requires positive milliseconds in range");
    if (window.advance && (!advance || !*advance || (size && *advance > *size)))
      report(window.advance->origin, "ksqlDB hopping advance must be positive and at most the window size");
    if (window.retention && (!retention || !*retention))
      report(window.retention->origin, "ksqlDB window retention is outside its valid range");
    if (window.grace && !grace)
      report(window.grace->origin, "ksqlDB grace period is outside its valid range");
    if (size && retention && (*retention < *size || (grace && *grace > *retention - *size)))
      report(window.retention->origin, "ksqlDB retention cannot be shorter than window size plus grace period");
  }
}

} // namespace quesail::sql::compiler
