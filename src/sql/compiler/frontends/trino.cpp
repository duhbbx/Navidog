#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "../sql_literal.hpp"
#include "../trino_prepared.hpp"
#include <algorithm>

namespace quesail::sql::compiler {

namespace {
constexpr std::pair<std::string_view, TrinoExplainType> explainTypes[] = {
    {"LOGICAL", TrinoExplainType::Logical}, {"DISTRIBUTED", TrinoExplainType::Distributed},
    {"VALIDATE", TrinoExplainType::Validate}, {"IO", TrinoExplainType::Io}};
constexpr std::pair<std::string_view, TrinoExplainFormat> explainFormats[] = {
    {"TEXT", TrinoExplainFormat::Text}, {"GRAPHVIZ", TrinoExplainFormat::Graphviz},
    {"JSON", TrinoExplainFormat::Json}};

template <class Enum, std::size_t Size>
std::string_view explainOptionName(Enum value, const std::pair<std::string_view, Enum> (&entries)[Size]) {
  for (const auto &[name, item] : entries)
    if (item == value) return name;
  return {};
}
}

std::string_view trinoExplainOptionName(TrinoExplainOptionValue value) {
  if (const auto *type = std::get_if<TrinoExplainType>(&value))
    return explainOptionName(*type, explainTypes);
  return explainOptionName(std::get<TrinoExplainFormat>(value), explainFormats);
}

std::string_view trinoExplainError(const TrinoExplain &explain, SqlExtension profile) {
  if ((explain.analyze && !explain.options.empty()) || (!explain.analyze && explain.verbose))
    return "Trino VERBOSE requires EXPLAIN ANALYZE, which does not accept TYPE or FORMAT";
  // The server uses the first option of each kind. Preserve duplicates in the AST and IR.
  std::optional<TrinoExplainType> type;
  std::optional<TrinoExplainFormat> format;
  for (const auto &option : explain.options) {
    if (const auto *value = std::get_if<TrinoExplainType>(&option.value)) {
      if (!type) type = *value;
    } else if (!format) {
      format = std::get<TrinoExplainFormat>(option.value);
    }
  }
  if (type == TrinoExplainType::Io && format == TrinoExplainFormat::Graphviz)
    return "Trino TYPE IO does not support FORMAT GRAPHVIZ";
  if (profile == SqlExtension::PrestoSql && format == TrinoExplainFormat::Json &&
      (type.value_or(TrinoExplainType::Distributed) == TrinoExplainType::Distributed ||
       type == TrinoExplainType::Logical))
    return "PrestoSQL 350 uses TEXT or GRAPHVIZ for logical and distributed plans";
  return {};
}

Statement TrinoParser::inspectionStatement() {
  using Kind = InspectionKind;
  using Object = InspectionObject;
  using Completion = NameCompletionKind;
  Statement s;
  s.kind = StatementKind::Inspect;
  auto &command = s.inspection.emplace();
  const bool legacy = context_.options.extension == SqlExtension::PrestoSql;
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto readTarget = [&](Completion kind, std::size_t limit) {
    command.target = referencedName(kind);
    if (command.target.size() > limit)
      fail("too many qualifiers in Trino inspection target", DiagnosticCode::InvalidQueryShape);
  };
  const auto nameScope = [&](Completion kind, std::size_t limit) {
    offer({"FROM", "IN", "LIKE"});
    if (eat("FROM") || eat("IN")) readTarget(kind, limit);
  };
  const auto likeFilter = [&] {
    const auto readLiteral = [&] {
      if (current().kind != TokenKind::String) fail("Trino inspection filter requires a string literal");
      auto token = take();
      return node({ExprKind::String, token.range, std::move(token.value), {}, {}});
    };
    if (!eat("LIKE")) return;
    command.pattern = readLiteral();
    offer({"ESCAPE"});
    if (eat("ESCAPE")) command.escape = readLiteral();
  };
  if (eat("DESCRIBE") || eat("DESC")) {
    if (asciiUpper(previous().value) == "DESCRIBE") offer({"INPUT", "OUTPUT"});
    command.kind = Kind::Describe;
    readTarget(Completion::Relation, 3);
    return s;
  }
  expect("SHOW");
  offer({"CATALOGS", "SCHEMAS", "TABLES", "COLUMNS", "FUNCTIONS", "CREATE", "STATS", "SESSION",
         "ROLES", "CURRENT ROLES", "ROLE GRANTS", "GRANTS"});
  if (eat("CATALOGS")) {
    command.kind = Kind::Catalogs;
    if (at("FROM") || at("IN")) fail("SHOW CATALOGS does not take a namespace");
  } else if (eat("SCHEMAS")) {
    command.kind = Kind::Schemas;
    nameScope(Completion::Database, 1);
  } else if (eat("TABLES") || eat("FUNCTIONS")) {
    command.kind = asciiUpper(previous().value) == "TABLES" ? Kind::Tables : Kind::Functions;
    if (!legacy || command.kind == Kind::Tables) nameScope(Completion::Schema, 2);
    else if (at("FROM") || at("IN"))
      fail("PrestoSQL 350 lists functions without a schema qualifier", DiagnosticCode::UnsupportedVersion);
  } else if (eat("COLUMNS")) {
    command.kind = Kind::Columns;
    offer({"FROM", "IN"});
    if (!eat("IN")) expect("FROM");
    readTarget(Completion::Relation, 3);
  } else if (eat("SESSION")) {
    command.kind = Kind::SessionProperties;
  } else if (eat("STATS")) {
    command.kind = Kind::TableStatistics;
    offer({"FOR"});
    expect("FOR");
    if (eat("(")) {
      auto query = statement(true);
      if (query.kind != StatementKind::Select) fail("SHOW STATS FOR requires a query");
      if (legacy && (!query.ctes.empty() || query.setOperation || query.valuesQuery ||
                     query.tableQuery != TableQuerySyntax::None || !query.orderBy.empty() ||
                     query.limit.syntax != LimitSyntax::None || query.limit.offset))
        fail("PrestoSQL 350 SHOW STATS FOR requires a single SELECT specification", DiagnosticCode::UnsupportedVersion);
      s.source = storeQuery(std::move(query));
      expect(")");
    } else readTarget(Completion::Relation, 3);
    return s;
  } else if (eat("CREATE")) {
    command.kind = Kind::CreateDefinition;
    if (legacy) offer({"TABLE", "SCHEMA", "VIEW", "MATERIALIZED VIEW"});
    else offer({"TABLE", "SCHEMA", "VIEW", "MATERIALIZED VIEW", "FUNCTION"});
    if (eat("TABLE")) readTarget(Completion::Table, 3);
    else if (eat("SCHEMA")) {
      command.object = Object::Schema;
      readTarget(Completion::Schema, 2);
    } else if (eat("VIEW")) {
      command.object = Object::View;
      readTarget(Completion::View, 3);
    } else if (eat("MATERIALIZED")) {
      offer({"VIEW"});
      expect("VIEW");
      command.object = Object::MaterializedView;
      readTarget(Completion::MaterializedView, 3);
    } else {
      if (legacy && at("FUNCTION"))
        fail("PrestoSQL 350 does not support SHOW CREATE FUNCTION", DiagnosticCode::UnsupportedVersion);
      expect("FUNCTION");
      command.object = Object::Function;
      readTarget(Completion::FunctionObject, 3);
    }
    return s;
  } else if (eat("GRANTS")) {
    command.kind = Kind::Grants;
    offer({"ON"});
    if (eat("ON")) {
      if (legacy) offer({"TABLE"});
      else offer({"TABLE", "SCHEMA"});
      if (eat("SCHEMA")) {
        if (legacy) fail("PrestoSQL 350 SHOW GRANTS only accepts a table", DiagnosticCode::UnsupportedVersion);
        command.object = Object::Schema;
        readTarget(Completion::Schema, 2);
      } else {
        eat("TABLE");
        readTarget(Completion::Relation, 3);
      }
    }
    return s;
  } else {
    if (eat("CURRENT")) {
      offer({"ROLES"});
      expect("ROLES");
      command.kind = Kind::CurrentRoles;
    } else if (eat("ROLE")) {
      offer({"GRANTS"});
      expect("GRANTS");
      command.kind = Kind::RoleGrants;
    } else {
      expect("ROLES");
      command.kind = Kind::Roles;
    }
    offer({"FROM", "IN"});
    if (eat("FROM") || eat("IN")) readTarget(Completion::Database, 1);
    return s;
  }
  likeFilter();
  return s;
}

void PrestoSqlParser::validateDialectStatement(const Statement &s) {
  switch (s.kind) {
  case StatementKind::Update: case StatementKind::Merge: case StatementKind::Truncate:
    context_.report(DiagnosticCode::UnsupportedVersion, s.range,
                    std::string(statementKindName(s.kind)) + " is unavailable in PrestoSQL 350");
    throw ParseFailure{};
  default:
    break;
  }
}

std::optional<TrinoImmediateAnalysis> analyzeTrinoImmediate(
    Compilation &outer, const ModelExpression &literal) {
  if (literal.kind != ExprKind::String) return {};
  const auto map = SqlLiteralMap::create(outer.dialect, outer.options, outer.source.text(),
      literal.origin, literal.value.size(), [&] { checkStop(outer); });
  const auto report = [&](DiagnosticCode code, SourceRange decoded, std::string message) {
    const auto source = map ? map->sourceRange(decoded) : std::nullopt;
    outer.report(code, source.value_or(literal.origin), "EXECUTE IMMEDIATE SQL: " + message);
  };
  Compilation body(outer.dialect, literal.value, outer.options, "<trino dynamic SQL>");
  lex(body);
  if (body.diagnostics.empty()) createParser(body)->parse();
  if (!body.diagnostics.empty()) {
    for (const auto &diagnostic : body.diagnostics)
      report(diagnostic.code, diagnostic.range, diagnostic.message);
    return {};
  }
  if (body.statements.size() != 1) {
    const auto origin = body.statements.size() > 1 ? body.statements[1].range : SourceRange{};
    report(DiagnosticCode::InvalidQueryShape, origin, "exactly one statement is required");
    return {};
  }
  TrinoImmediateAnalysis result;
  const auto &root = body.statements.front();
  const bool prepares = root.prepared && root.prepared->action == PreparedAction::Prepare;
  for (const auto &token : body.tokens) {
    checkStop(outer);
    if (token.kind == TokenKind::Symbol && token.value == ";") {
      report(DiagnosticCode::ExpectedToken, token.range, "remove the statement terminator inside the string");
      return {};
    }
    if (!prepares && token.kind == TokenKind::Parameter && token.value == "?")
      ++result.argumentCount;
  }
  if (root.prepared && (root.prepared->action == PreparedAction::Execute ||
                        root.prepared->action == PreparedAction::ExecuteImmediate)) {
    report(DiagnosticCode::InvalidQueryShape, root.range, "a nested EXECUTE cannot be invoked directly");
    return {};
  }
  result.preservesScope = root.kind == StatementKind::Select || root.kind == StatementKind::Inspect ||
      (root.trinoExplain && !root.trinoExplain->analyze) ||
      (root.prepared && (root.prepared->action == PreparedAction::DescribeInput ||
                         root.prepared->action == PreparedAction::DescribeOutput));
  return result;
}

bool TrinoParser::dialectPreparedAhead() const {
  return at("PREPARE") || at("EXECUTE") || at("DEALLOCATE") ||
      (at("DESCRIBE") && (at("INPUT", 1) || at("OUTPUT", 1)) &&
       (tokens_.at(std::min(cursor_ + 2, tokens_.size() - 1)).kind != TokenKind::End &&
        !at(";", 2) && !at(".", 2)));
}

Statement TrinoParser::dialectPrepared() {
  Statement result;
  result.kind = StatementKind::Prepared;
  auto &command = result.prepared.emplace();
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto handle = [&] {
    if (completionNameAhead()) nameCompletionProbe_->preparedName = true;
    return namePart();
  };
  if (eat("PREPARE")) {
    if (preparing_) fail("Trino cannot prepare another PREPARE", DiagnosticCode::InvalidQueryShape);
    command.action = PreparedAction::Prepare;
    command.name = namePart();
    offer({"FROM"});
    expect("FROM");
    offer({"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "DELETE FROM", "CREATE TABLE", "CREATE VIEW",
           "EXPLAIN", "SHOW"});
    if (completionNameAhead() && context_.options.extension != SqlExtension::PrestoSql)
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"UPDATE", "MERGE INTO"});
    const auto first = cursor_;
    struct PrepareBody {
      bool &active;
      explicit PrepareBody(bool &setting) : active(setting) { active = true; }
      ~PrepareBody() { active = false; }
    } guard(preparing_);
    auto body = statement();
    if (body.trinoSession && body.trinoSession->action == TrinoSessionAction::Use)
      fail("Trino USE is unavailable as a prepared statement body", DiagnosticCode::InvalidQueryShape);
    std::size_t count = 0;
    for (auto index = first; index < cursor_; ++index) {
      checkStop(context_);
      const auto &token = tokens_[index];
      count += token.kind == TokenKind::Parameter && token.value == "?";
    }
    command.parameterCount = count;
    result.source = storeQuery(std::move(body));
  } else if (eat("EXECUTE")) {
    const auto immediate = featureStatus(context_.dialect, context_.options, SqlFeature::TrinoExecuteImmediate);
    if (immediate == FeatureStatus::Available) offer({"IMMEDIATE"});
    if (at("IMMEDIATE") && tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).kind == TokenKind::String) {
      if (immediate != FeatureStatus::Available)
        fail("EXECUTE IMMEDIATE requires Trino 418 or newer", DiagnosticCode::UnsupportedVersion);
      take();
      command.action = PreparedAction::ExecuteImmediate;
      command.source = primary();
    } else {
      if (preparing_) fail("Trino cannot prepare EXECUTE", DiagnosticCode::InvalidQueryShape);
      command.action = PreparedAction::Execute;
      command.name = handle();
    }
    offer({"USING"});
    if (eat("USING")) {
      do {
        if (command.arguments.size() >= context_.options.limits.columnsPerQuery)
          fail("EXECUTE argument count exceeds the list limit", DiagnosticCode::ResourceLimit);
        const auto argument = expression();
        requireScalar(argument);
        command.arguments.push_back(argument);
      } while (eat(","));
    }
  } else if (eat("DEALLOCATE")) {
    if (preparing_) fail("Trino cannot prepare DEALLOCATE", DiagnosticCode::InvalidQueryShape);
    command.action = PreparedAction::Deallocate;
    offer({"PREPARE"});
    expect("PREPARE");
    command.name = handle();
  } else {
    expect("DESCRIBE");
    if (eat("INPUT")) command.action = PreparedAction::DescribeInput;
    else {
      expect("OUTPUT");
      command.action = PreparedAction::DescribeOutput;
    }
    command.name = handle();
  }
  return result;
}

bool TrinoParser::sessionStatementAhead() const {
  return at("USE") || (at("RESET") && at("SESSION", 1)) ||
      (at("SET") && (at("SESSION", 1) || at("PATH", 1) || at("ROLE", 1) || at("TIME", 1) ||
        (nameCompletionProbe_ && tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin ==
                                 nameCompletionProbe_->offset)));
}

ExprId TrinoParser::specializedValue() {
  if (!at("CURRENT_PATH") && !at("CURRENT_CATALOG") && !at("CURRENT_SCHEMA")) return 0;
  if (!at("CURRENT_PATH") &&
      featureStatus(context_.dialect, context_.options, SqlFeature::TrinoCurrentNamespace) != FeatureStatus::Available)
    return 0; // Older releases treat these spellings as identifiers.
  const auto keyword = take();
  return node({ExprKind::Call, keyword.range, "KEYWORD",
               {{context_.ast.intern(asciiUpper(keyword.value)), false, keyword.range}}, {}});
}

Statement TrinoParser::sessionStatement() {
  using Action = TrinoSessionAction;
  Statement s;
  s.kind = StatementKind::TrinoSession;
  auto &command = s.trinoSession.emplace();
  command.origin.begin = current().range.begin;
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("USE")) {
    command.name = referencedName(NameCompletionKind::Schema);
  } else {
    const bool set = eat("SET");
    if (!set) expect("RESET");
    const auto zone = featureStatus(context_.dialect, context_.options, SqlFeature::TrinoSetTimeZone);
    if (set) {
      offer({"SESSION", "PATH", "ROLE"});
      if (zone == FeatureStatus::Available && completionNameAhead())
        nameCompletionProbe_->keywords.emplace_back("TIME ZONE");
    }
    if (set && eat("PATH")) {
      command.action = Action::SetPath;
      do {
        syntaxNode();
        if (command.path.size() >= 128) fail("Trino SQL path has too many entries", DiagnosticCode::ResourceLimit);
        auto path = referencedName(NameCompletionKind::Schema);
        if (path.size() > 2) fail("Trino SQL path entries use schema or catalog.schema");
        command.path.push_back(std::move(path));
      } while (eat(","));
    } else if (set && eat("ROLE")) {
      command.action = Action::SetRole;
      offer({"ALL", "NONE"});
      if (eat("ALL")) command.role = TrinoRoleSelection::All;
      else if (eat("NONE")) command.role = TrinoRoleSelection::None;
      else command.name.push_back(namePart());
      const auto hasCatalog = featureStatus(context_.dialect, context_.options, SqlFeature::TrinoRoleCatalog) == FeatureStatus::Available;
      if (hasCatalog) offer({"IN"});
      if (eat("IN")) {
        if (!hasCatalog) fail("SET ROLE IN requires Trino 362 or newer", DiagnosticCode::UnsupportedVersion);
        command.roleCatalog = referencedName(NameCompletionKind::Database);
        if (command.roleCatalog.size() != 1) fail("Trino SET ROLE IN expects a single catalog name");
      }
    } else if (set && eat("TIME")) {
      if (zone != FeatureStatus::Available)
        fail("SET TIME ZONE requires Trino 359 or newer", DiagnosticCode::UnsupportedVersion);
      command.action = Action::SetTimeZone;
      offer({"ZONE"});
      expect("ZONE");
      offer({"LOCAL", "INTERVAL"});
      if (!eat("LOCAL")) {
        command.value = expression();
        requireScalar(command.value);
      }
    } else {
      command.action = set ? Action::SetProperty : Action::ResetProperty;
      expect("SESSION");
      if (at("AUTHORIZATION") && !at("=", 1))
        fail("session authorization commands need a dedicated principal parser", DiagnosticCode::UnsupportedSyntax);
      command.name = qualifiedName();
      if (set) {
        expect("=");
        command.value = expression();
        requireScalar(command.value);
      }
    }
  }
  if (command.name.size() > 2)
    fail("Trino session commands accept at most a catalog and an unqualified name", DiagnosticCode::InvalidQueryShape);
  command.origin.end = previous().range.end;
  return s;
}

std::string_view trinoSessionActionName(TrinoSessionAction action) {
  switch (action) {
  case TrinoSessionAction::Use: return "USE";
  case TrinoSessionAction::SetProperty: return "SET SESSION";
  case TrinoSessionAction::ResetProperty: return "RESET SESSION";
  case TrinoSessionAction::SetPath: return "SET PATH";
  case TrinoSessionAction::SetRole: return "SET ROLE";
  case TrinoSessionAction::SetTimeZone: return "SET TIME ZONE";
  }
  return {};
}

Statement TrinoParser::dialectExplain() {
  const auto begin = take().range.begin;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Trino EXPLAIN nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting {
    std::size_t &depth;
    explicit Nesting(std::size_t &value) : depth(value) { ++depth; }
    ~Nesting() { --depth; }
  } nesting(depth_);
  Statement result;
  result.kind = StatementKind::Explain;
  auto &explain = result.trinoExplain.emplace();
  explain.origin.begin = begin;
  const auto offer = [&](std::initializer_list<const char *> keywords) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywordPunctuation = true;
    nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
    if (context_.options.extension == SqlExtension::PrestoSql) {
      auto &words = nameCompletionProbe_->keywords;
      words.erase(std::remove_if(words.begin(), words.end(), [](std::string_view word) {
        return word == "UPDATE" || word == "MERGE INTO";
      }), words.end());
    }
  };
  offer({"ANALYZE", "SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"});
  explain.analyze = eat("ANALYZE");
  if (explain.analyze) {
    offer({"VERBOSE", "SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"});
    explain.verbose = eat("VERBOSE");
  } else if (at("(") && !queryAhead()) {
    take();
    do {
      syntaxNode();
      offer({"TYPE", "FORMAT"});
      const auto start = current().range.begin;
      const auto option = [&](const auto &entries) -> TrinoExplainOptionValue {
        if (completionNameAhead()) {
          auto &site = *nameCompletionProbe_;
          site.keywordPunctuation = true;
          site.keywords.clear();
          for (const auto &entry : entries) site.keywords.emplace_back(entry.first);
        }
        for (const auto &[name, value] : entries)
          if (eat(name)) return value;
        fail("invalid Trino EXPLAIN option value");
      };
      TrinoExplainOptionValue value;
      if (eat("TYPE"))
        value = option(explainTypes);
      else if (eat("FORMAT"))
        value = option(explainFormats);
      else
        fail("expected TYPE or FORMAT in Trino EXPLAIN");
      explain.options.push_back({value, {start, previous().range.end}});
    } while (eat(","));
    expect(")");
  }
  explain.origin.end = previous().range.end;
  if (explain.verbose || !explain.options.empty())
    offer({"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "UPDATE", "DELETE FROM", "MERGE INTO"});
  result.source = storeQuery(statement());
  return result;
}

Parser::DmlGrammar TrinoParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.defaultExpression = false;
  grammar.leadingWith = false;
  return grammar;
}

std::pair<std::string, int> TrinoParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 70};
  if (at("%")) return {"%", 90};
  return Parser::binaryOperator();
}

void TrinoParser::pagination(SelectStatement &query) {
  const auto offer = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (query.limit.syntax != LimitSyntax::None && (at("OFFSET") || at("LIMIT") || at("FETCH")))
    fail("a second row limit requires an outer Trino query");
  offer({"OFFSET", "LIMIT", "FETCH FIRST", "FETCH NEXT"});
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
    offer({"LIMIT", "FETCH FIRST", "FETCH NEXT"});
  }
  if (eat("LIMIT")) {
    offer({"ALL"});
    if (!eat("ALL")) query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::LimitOffset;
    if (at("OFFSET")) fail("Trino OFFSET must precede LIMIT");
  } else {
    offsetFetch(query, false);
  }
}

bool TrinoParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted)
    return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (name != "ARRAY" && name != "MAP" && name != "ROW") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Trino structured type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting {
    std::size_t &depth;
    explicit Nesting(std::size_t &value) : depth(value) { ++depth; }
    ~Nesting() { --depth; }
  } nesting(depth_);
  const auto begin = type.origin.begin;
  expect("(");
  if (name != "ARRAY") {
    using Structured = BasicTypeSpec<QualifiedName>::Structured;
    auto structure = std::make_shared<Structured>();
    if (name == "MAP") {
      structure->kind = StructuredTypeKind::Map;
      structure->fields.push_back(typeSpec());
      expect(",");
      structure->fields.push_back(typeSpec());
    } else {
      structure->kind = StructuredTypeKind::Row;
      do {
        if (structure->fields.size() >= context_.options.limits.columnsPerQuery)
          fail("Trino ROW field limit exceeded", DiagnosticCode::ResourceLimit);
        auto &field = structure->names.emplace_back();
        const auto next = cursor_ + 1 < tokens_.size() ? tokens_[cursor_ + 1].kind : TokenKind::End;
        const bool typeModifier = (at("DOUBLE") && at("PRECISION", 1)) ||
            ((at("TIME") || at("TIMESTAMP")) && (at("WITH", 1) || at("WITHOUT", 1))) ||
            ((at("CHAR") || at("CHARACTER")) && at("VARYING", 1));
        if (nameToken() && !typeModifier && (next == TokenKind::Word || next == TokenKind::Identifier))
          field.push_back(namePart());
        structure->fields.push_back(typeSpec());
      } while (eat(","));
    }
    expect(")");
    type.structured = std::move(structure);
    return true;
  }
  std::size_t dimensions = 1;
  while (at("ARRAY") && at("(", 1)) {
    if (++dimensions + depth_ > 33 || dimensions + depth_ - 1 > context_.options.limits.nesting)
      fail("Trino ARRAY type nesting limit exceeded", DiagnosticCode::ResourceLimit);
    take();
    take();
  }
  auto element = typeSpec();
  for (std::size_t i = 0; i < dimensions; ++i) expect(")");
  element.arrayDimensions += static_cast<int>(dimensions);
  if (element.arrayDimensions > 32)
    fail("Trino ARRAY type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  element.origin.begin = begin;
  type = std::move(element);
  return true;
}

bool TrinoParser::dialectRowSourceAhead() const {
  return at("UNNEST") && at("(", 1);
}

bool TrinoParser::nameToken() const {
  // Trino keeps these descriptor keywords available as ordinary identifiers.
  return at("INPUT") || at("OUTPUT") || at("VALUE") || (!at("UNNEST") && Parser::nameToken());
}

TableSource TrinoParser::dialectRowSource() {
  const auto begin = take().range.begin;
  expect("(");
  TableSource source;
  auto &unnest = source.trinoUnnest.emplace();
  do {
    if (unnest.arguments.size() >= context_.options.limits.columnsPerQuery)
      fail("Trino UNNEST argument limit exceeded", DiagnosticCode::ResourceLimit);
    const auto argument = expression();
    requireScalar(argument);
    unnest.arguments.push_back(argument);
  } while (eat(","));
  expect(")");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH ORDINALITY", "AS"};
  if (eat("WITH")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ORDINALITY"};
    expect("ORDINALITY");
    unnest.withOrdinality = true;
  }
  unnest.origin = {begin, previous().range.end};
  source.alias = alias(true);
  if (source.alias && eat("(")) {
    do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("Trino UNNEST column alias limit exceeded", DiagnosticCode::ResourceLimit);
      source.columnAliases.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  source.range = {begin, previous().range.end};
  return source;
}

bool trinoMapConstructor(const ModelExpression &expression) {
  return expression.kind == ExprKind::Call && expression.name.size() == 1 &&
      asciiUpper(expression.name.front()) == "MAP";
}

SqlType trinoOrdinalityType() {
  SqlType type;
  type.family = TypeFamily::Integer;
  type.bits = 64;
  type.unsignedInteger = false;
  type.nullability = Nullability::Nullable; // An outer join on UNNEST can null-pad this field.
  return type;
}

std::vector<ColumnDefinition> trinoUnnestFields(const SqlType &argument) {
  std::vector<ColumnDefinition> result;
  const auto append = [&](std::string name, SqlType type) {
    type.nullability = Nullability::Nullable;
    const auto category = valueCategory(type);
    result.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
  };
  if (argument.structured &&
      ((argument.arrayDimensions == 1 && argument.structured->kind == StructuredTypeKind::Row) ||
       (!argument.arrayDimensions && argument.structured->kind == StructuredTypeKind::Map))) {
    const auto &structure = *argument.structured;
    for (std::size_t i = 0; i < structure.fields.size(); ++i)
      append(i < structure.names.size() ? structure.names[i] : std::string{}, structure.fields[i]);
  } else if (argument.arrayDimensions > 0) {
    auto element = argument;
    --element.arrayDimensions;
    append({}, std::move(element));
  }
  return result;
}

bool TrinoParser::customWildcardProjection(Projection &projection, std::size_t begin) {
  if (context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::PrestoSql)
    return false;
  auto operand = projection.expression;
  const auto &written = context_.ast.expression(operand);
  auto kind = ExprKind::TrinoRowWildcard;
  auto end = written.range.end;
  if (written.kind == ExprKind::Star) {
    if (written.name.size() < 2) return false;
    if (written.range.begin != begin) fail("Trino requires parentheses around the row expression before .*");
    auto parts = written.name;
    parts.pop_back();
    const auto nameRange = SourceRange{parts.front().range.begin, parts.back().range.end};
    operand = node({ExprKind::Name, nameRange, {}, std::move(parts), {}});
    kind = ExprKind::TrinoRelationOrRowWildcard;
  } else {
    if (!at(".") || !at("*", 1)) return false;
    take();
    end = take().range.end;
    if (written.kind == ExprKind::Name) kind = ExprKind::TrinoRelationOrRowWildcard;
  }
  projection.expression = node({kind, {begin, end}, {}, {}, {operand}});
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("AS (");
  if (eat("AS")) columnList(projection.trinoWildcardAliases);
  else if (at("(") || nameToken())
    fail("Trino row wildcard output aliases use AS (alias, ...)");
  return true;
}

ExprId TrinoParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[") || (at(".") && !at("*", 1))) {
    if (++depth >= context_.options.limits.nesting)
      fail("Trino row or subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("[")) {
      const auto index = expression();
      requireScalar(index);
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end},
                   std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
    } else {
      expect(".");
      auto field = namePart();
      base = node({ExprKind::TrinoRowField, {begin, field.range.end}, {}, {std::move(field)}, {base}});
    }
  }
  return base;
}

} // namespace quesail::sql::compiler
