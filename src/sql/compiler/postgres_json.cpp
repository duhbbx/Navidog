#include "parser.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"

namespace quesail::sql::compiler {
void Parser::notePostgresJson(PostgresJsonCompletion site, std::initializer_list<const char *> choices) {
  if (!completionNameAhead()) return;
  auto &probe = *nameCompletionProbe_;
  probe.postgresJson = site;
  probe.keywordPunctuation = true;
  probe.keywords.assign(choices.begin(), choices.end());
}
std::string_view postgresJsonPredicateKindName(PostgresJsonPredicateKind kind) {
  switch (kind) {
  case PostgresJsonPredicateKind::Default: return {};
  case PostgresJsonPredicateKind::Value: return "VALUE";
  case PostgresJsonPredicateKind::Scalar: return "SCALAR";
  case PostgresJsonPredicateKind::Array: return "ARRAY";
  case PostgresJsonPredicateKind::Object: return "OBJECT";
  }
  return {};
}
ExprId Parser::postgresJsonPredicate(ExprId input, std::size_t begin, bool negated) {
  if (!context_.options.postgresAtLeast(16))
    fail("IS JSON requires PostgreSQL 16 or later", DiagnosticCode::UnsupportedVersion);
  expect("JSON");
  using Kind = PostgresJsonPredicateKind;
  using Site = PostgresJsonPredicateCompletion;
  const auto offer = [&](Site site) {
    if (completionNameAhead()) nameCompletionProbe_->postgresJsonPredicate = site;
  };
  PostgresJsonPredicate predicate;
  predicate.negated = negated;
  offer(Site::Kind);
  for (const auto kind : {Kind::Value, Kind::Scalar, Kind::Array, Kind::Object})
    if (eat(postgresJsonPredicateKindName(kind))) {
      predicate.kind = kind;
      offer(Site::Uniqueness);
      break;
    }
  if (at("WITH") || at("WITHOUT")) {
    predicate.keys = eat("WITH") ? PostgresJsonKeys::WithUnique : PostgresJsonKeys::WithoutUnique;
    if (predicate.keys == PostgresJsonKeys::WithoutUnique) expect("WITHOUT");
    offer(Site::UniqueKeyword);
    expect("UNIQUE");
    offer(Site::KeysKeyword);
    eat("KEYS");
  }
  Expr expression{ExprKind::PostgresJsonPredicate, {begin, previous().range.end}, "", {}, {input}};
  expression.postgresJsonPredicate = predicate;
  return node(std::move(expression));
}
PostgresJsonFormat Parser::postgresJsonFormat() {
  using Format = PostgresJsonFormat;
  using Site = PostgresJsonCompletion;
  if (!eat("FORMAT")) return Format::Default;
  notePostgresJson(Site::Format, {"JSON"});
  expect("JSON");
  if (!eat("ENCODING")) return Format::Json;
  notePostgresJson(Site::Format, {"UTF8"});
  const auto encoding = namePart();
  if (asciiUpper(context_.ast.identifier(encoding.identifier)) != "UTF8") {
    context_.report(DiagnosticCode::InvalidQueryShape, encoding.range,
                    "PostgreSQL SQL/JSON supports UTF8 encoding for bytea");
    throw ParseFailure{};
  }
  return Format::JsonUtf8;
}
PostgresJsonWrapper Parser::postgresJsonWrapper() {
  using Site = PostgresJsonCompletion;
  using Wrapper = PostgresJsonWrapper;
  if (!at("WITH") && !at("WITHOUT")) return Wrapper::Default;
  Wrapper result;
  if (eat("WITHOUT")) {
    result = Wrapper::Without;
    notePostgresJson(Site::Wrapper, {"ARRAY WRAPPER", "WRAPPER"});
  } else {
    expect("WITH");
    notePostgresJson(Site::Wrapper, {"CONDITIONAL WRAPPER", "UNCONDITIONAL WRAPPER", "ARRAY WRAPPER", "WRAPPER"});
    if (eat("CONDITIONAL")) result = Wrapper::Conditional;
    else {
      eat("UNCONDITIONAL");
      result = Wrapper::Unconditional;
    }
  }
  eat("ARRAY");
  expect("WRAPPER");
  return result;
}
PostgresJsonQuotes Parser::postgresJsonQuotes() {
  using Site = PostgresJsonCompletion;
  using Quotes = PostgresJsonQuotes;
  if (!at("KEEP") && !at("OMIT")) return Quotes::Default;
  const auto result = eat("KEEP") ? Quotes::Keep : Quotes::Omit;
  if (result == Quotes::Omit) expect("OMIT");
  notePostgresJson(Site::Quotes, {"QUOTES"});
  expect("QUOTES");
  if (eat("ON")) {
    notePostgresJson(Site::Quotes, {"SCALAR STRING"});
    expect("SCALAR");
    expect("STRING");
  }
  return result;
}
bool Parser::postgresJsonBehaviorAhead() const {
  return at("NULL") || at("ERROR") || at("DEFAULT") || at("TRUE") ||
         at("FALSE") || at("UNKNOWN") || at("EMPTY");
}
PostgresJsonBehavior Parser::postgresJsonBehavior() {
  using Response = PostgresJsonResponse;
  PostgresJsonBehavior result;
  result.origin.begin = current().range.begin;
  if (eat("NULL")) result.response = Response::Null;
  else if (eat("ERROR")) result.response = Response::Error;
  else if (eat("TRUE")) result.response = Response::True;
  else if (eat("FALSE")) result.response = Response::False;
  else if (eat("UNKNOWN")) result.response = Response::Unknown;
  else if (eat("EMPTY")) {
    if (eat("OBJECT")) result.response = Response::EmptyObject;
    else {
      eat("ARRAY");
      result.response = Response::EmptyArray;
    }
  } else {
    expect("DEFAULT");
    result.response = Response::Default;
    notePostgresJson(PostgresJsonCompletion::Fallback);
    result.fallback = expression();
    requireScalar(result.fallback);
  }
  result.origin.end = previous().range.end;
  return result;
}

ExprId Parser::postgresJsonFunction(QualifiedName name, std::size_t begin) {
  using Function = PostgresJsonFunction;
  using Format = PostgresJsonFormat;
  using Wrapper = PostgresJsonWrapper;
  using Quotes = PostgresJsonQuotes;
  using Response = PostgresJsonResponse;
  using Site = PostgresJsonCompletion;
  if (!context_.options.postgresAtLeast(17))
    fail("these SQL/JSON query functions require PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);

  BasicPostgresJsonCall<NamePart> syntax;
  const auto function = asciiUpper(context_.ast.identifier(name.front().identifier));
  if (function == "JSON_VALUE") syntax.function = Function::Value;
  else if (function == "JSON_QUERY") syntax.function = Function::Query;
  const bool query = syntax.function == Function::Query;
  const bool exists = syntax.function == Function::Exists;

  const auto scalar = [&] {
    const auto id = expression();
    requireScalar(id);
    return id;
  };
  std::vector<ExprId> operands{scalar()};
  notePostgresJson(Site::AfterDocument, {"FORMAT JSON"});
  syntax.inputFormat = postgresJsonFormat();
  expect(",");
  notePostgresJson(Site::Path);
  operands.push_back(scalar());

  std::shared_ptr<const BasicTypeSpec<QualifiedName>> returns;
  const auto clauses = [&] {
    if (!completionNameAhead()) return;
    auto &probe = *nameCompletionProbe_;
    probe.postgresJson = Site::Clauses;
    probe.keywordPunctuation = true;
    probe.keywords.clear();
    if (syntax.onError != Response::Unspecified) return;
    const auto put = [&](const char *phrase) { probe.keywords.emplace_back(phrase); };
    if (syntax.onEmpty == Response::Unspecified) {
      if (!returns && syntax.wrapper == Wrapper::Default && syntax.quotes == Quotes::Default) {
        if (syntax.passing.empty()) put("PASSING");
        if (!exists) put("RETURNING");
      }
      if (query && returns && syntax.outputFormat == Format::Default &&
          syntax.wrapper == Wrapper::Default && syntax.quotes == Quotes::Default)
        put("FORMAT JSON");
      if (query && syntax.quotes == Quotes::Default) {
        if (syntax.wrapper == Wrapper::Default) {
          put("WITH CONDITIONAL WRAPPER");
          put("WITH UNCONDITIONAL WRAPPER");
          put("WITHOUT WRAPPER");
        }
        if (syntax.wrapper == Wrapper::Default || syntax.wrapper == Wrapper::Without) {
          put("KEEP QUOTES");
          put("OMIT QUOTES");
        }
      }
      if (!exists) {
        put("NULL ON EMPTY");
        put("ERROR ON EMPTY");
        if (query) {
          put("EMPTY ARRAY ON EMPTY");
          put("EMPTY OBJECT ON EMPTY");
        }
      }
    }
    put("ERROR ON ERROR");
    if (exists) {
      put("TRUE ON ERROR");
      put("FALSE ON ERROR");
      put("UNKNOWN ON ERROR");
    } else {
      put("NULL ON ERROR");
      put("DEFAULT");
      if (query) {
        put("EMPTY ARRAY ON ERROR");
        put("EMPTY OBJECT ON ERROR");
      }
    }
  };
  clauses();
  if (eat("PASSING")) {
    do {
      if (syntax.passing.size() >= context_.options.limits.columnsPerQuery)
        fail("SQL/JSON PASSING argument limit exceeded", DiagnosticCode::ResourceLimit);
      operands.push_back(scalar());
      notePostgresJson(Site::Clauses, {"FORMAT JSON", "AS"});
      const auto argumentFormat = postgresJsonFormat();
      expect("AS");
      notePostgresJson(Site::PassingName);
      syntax.passing.push_back({namePart(true), argumentFormat});
    } while (eat(","));
    clauses();
  }
  if (!exists && eat("RETURNING")) {
    notePostgresJson(Site::ResultType);
    returns = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
    if (query) syntax.outputFormat = postgresJsonFormat();
    else if (at("FORMAT")) fail("JSON_VALUE RETURNING cannot specify FORMAT JSON", DiagnosticCode::InvalidQueryShape);
    clauses();
  }
  if (query && (at("WITH") || at("WITHOUT"))) {
    syntax.wrapper = postgresJsonWrapper();
    clauses();
  }
  if (query && (at("KEEP") || at("OMIT"))) {
    syntax.quotes = postgresJsonQuotes();
    clauses();
  }
  while (postgresJsonBehaviorAhead()) {
    const auto behavior = postgresJsonBehavior();
    expect("ON");
    if (exists || syntax.onEmpty != Response::Unspecified || syntax.onError != Response::Unspecified)
      notePostgresJson(Site::ResponseEvent, {"ERROR"});
    else
      notePostgresJson(Site::ResponseEvent, {"EMPTY", "ERROR"});
    if (!exists && eat("EMPTY")) {
      if (syntax.onEmpty != Response::Unspecified || syntax.onError != Response::Unspecified)
        fail("SQL/JSON ON EMPTY must appear once before ON ERROR");
      syntax.onEmpty = behavior.response;
    } else {
      expect("ERROR");
      if (syntax.onError != Response::Unspecified) fail("SQL/JSON ON ERROR may appear only once");
      syntax.onError = behavior.response;
    }
    if (behavior.fallback) operands.push_back(behavior.fallback);
    clauses();
  }
  expect(")");
  Expr expression{ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(operands)};
  expression.castType = std::move(returns);
  expression.postgresJson = std::make_shared<const BasicPostgresJsonCall<NamePart>>(std::move(syntax));
  return node(std::move(expression));
}

namespace {
bool nativeType(const SqlType &type, std::string_view name) {
  const auto &spelling = type.opaqueName;
  return !type.arrayDimensions &&
         ((spelling.size() == 1 && spelling.front() == name) ||
          (spelling.size() == 2 && spelling.front() == "pg_catalog" && spelling.back() == name));
}
bool isText(const SqlType &type) {
  return !type.arrayDimensions &&
         (type.family == TypeFamily::String || type.family == TypeFamily::Character ||
          type.family == TypeFamily::VarCharacter || nativeType(type, "name"));
}
bool isBytea(const SqlType &type) {
  return !type.arrayDimensions && (type.family == TypeFamily::VarBinary || nativeType(type, "bytea"));
}
bool definitelyKnown(const SqlType &type) {
  return type.arrayDimensions || (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) ||
         nativeType(type, "json") || nativeType(type, "jsonb") || nativeType(type, "jsonpath");
}
bool validFallbackRoot(const ModelExpression &e) {
  switch (e.kind) {
  case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::Boolean:
  case ExprKind::BinaryLiteral: case ExprKind::TypedLiteral: case ExprKind::Interval:
  case ExprKind::Collate: case ExprKind::Cast: case ExprKind::Extract:
    return true;
  case ExprKind::Unary: return e.value != "NOT";
  case ExprKind::Binary: return e.value != "AND" && e.value != "OR";
  case ExprKind::Call: {
    if (callKind(e, Dialect::PostgreSQL) == RoutineKind::Aggregate ||
        callKind(e, Dialect::PostgreSQL) == RoutineKind::Window ||
        e.postgresJson || e.name.empty() || e.value == "KEYWORD") return false;
    if (e.name.size() != 1 || (!e.nameQuoted.empty() && e.nameQuoted.front())) return true;
    const auto name = asciiUpper(e.name.front());
    return name != "COALESCE" && name != "NULLIF" && name != "GREATEST" && name != "LEAST";
  }
  default: return false;
  }
}
void validateFallback(Compilation &c, const ModelStatement &q, ExprId id) {
  const auto *root = &q.expressions.at(id);
  while ((root->kind == ExprKind::Cast || root->kind == ExprKind::Collate) && !root->operands.empty()) {
    const auto &operand = q.expressions.at(root->operands.front());
    if (root->kind == ExprKind::Cast && operand.kind != ExprKind::Parameter) {
      auto input = c.model.types.get(operand.sqlType);
      auto output = c.model.types.get(root->sqlType);
      input.nullability = output.nullability;
      // Native casts can become function calls, for example int to bigint.
      // Identity casts and ordinary text conversions retain the inner shape.
      if (input != output && !(output.family == TypeFamily::String && !output.arrayDimensions))
        break;
    }
    root = &operand;
  }
  if (!validFallbackRoot(*root)) {
    c.report(DiagnosticCode::InvalidQueryShape, root->origin,
             "SQL/JSON DEFAULT requires a constant, scalar function or operator expression");
    return;
  }
  std::vector<ExprId> pending{id};
  while (!pending.empty()) {
    checkStop(c);
    const auto &part = q.expressions.at(pending.back());
    pending.pop_back();
    if (part.kind == ExprKind::Name || part.kind == ExprKind::Star ||
        part.kind == ExprKind::Window || part.kind == ExprKind::AggregateFilter ||
        callKind(part, Dialect::PostgreSQL) == RoutineKind::Aggregate ||
        callKind(part, Dialect::PostgreSQL) == RoutineKind::Window ||
        callKind(part, Dialect::PostgreSQL) == RoutineKind::TableFunction) {
      c.report(DiagnosticCode::InvalidQueryShape, part.origin,
               "SQL/JSON DEFAULT cannot reference a row, aggregate, window or set-returning expression");
      return;
    }
    pending.insert(pending.end(), part.operands.begin(), part.operands.end());
  }
}
void validateDocument(Compilation &c, const ModelStatement &q, ExprId id, PostgresJsonFormat format) {
  const auto &expr = q.expressions.at(id);
  const auto &type = c.model.types.get(expr.sqlType);
  if (format == PostgresJsonFormat::JsonUtf8 && !isBytea(type) &&
      (definitelyKnown(type) || expr.kind == ExprKind::String || expr.kind == ExprKind::Null))
    c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "FORMAT JSON ENCODING UTF8 requires a bytea input");
  else if (definitelyKnown(type) && !isText(type) && !nativeType(type, "json") &&
           !nativeType(type, "jsonb") && !(isBytea(type) && format != PostgresJsonFormat::Default))
    c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "SQL/JSON context must be JSON, JSONB, text or bytea with FORMAT JSON");
  if (expr.kind == ExprKind::String && !possibleJsonLiteral(expr.value))
    c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "invalid JSON context literal");
}
void validatePassing(Compilation &c, const ModelStatement &q, ExprId id, PostgresJsonFormat format) {
  if (format == PostgresJsonFormat::Default) return;
  const auto &expr = q.expressions.at(id);
  if (expr.kind == ExprKind::String && !possibleJsonLiteral(expr.value))
    c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "invalid PASSING FORMAT JSON literal");
  const auto &type = c.model.types.get(expr.sqlType);
  if (format == PostgresJsonFormat::JsonUtf8 && !isBytea(type) &&
      (definitelyKnown(type) || expr.kind == ExprKind::String || expr.kind == ExprKind::Null))
    c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "PASSING FORMAT JSON ENCODING UTF8 requires bytea");
}
void validateOutputFormat(Compilation &c, const SqlType &type, PostgresJsonFormat format, SourceRange origin) {
  if (!definitelyKnown(type)) return;
  if (format == PostgresJsonFormat::JsonUtf8 && !isBytea(type))
    c.report(DiagnosticCode::InvalidQueryShape, origin, "FORMAT JSON ENCODING UTF8 requires a bytea output");
  else if (format == PostgresJsonFormat::Json && !isText(type) && !isBytea(type) &&
           !nativeType(type, "json") && !nativeType(type, "jsonb"))
    c.report(DiagnosticCode::InvalidQueryShape, origin, "this SQL/JSON RETURNING type cannot use FORMAT JSON");
}
bool validResponse(PostgresJsonResponse response, PostgresJsonFunction function) {
  using Response = PostgresJsonResponse;
  using Function = PostgresJsonFunction;
  if (response == Response::Unspecified || response == Response::Error) return true;
  if (function == Function::Exists)
    return response == Response::True || response == Response::False || response == Response::Unknown;
  if (response == Response::Null || response == Response::Default) return true;
  return function == Function::Query && (response == Response::EmptyArray || response == Response::EmptyObject);
}
void validateWrapperQuotes(Compilation &c, PostgresJsonWrapper wrapper,
                           PostgresJsonQuotes quotes, SourceRange origin) {
  if (wrapper != PostgresJsonWrapper::Default && wrapper != PostgresJsonWrapper::Without &&
      quotes != PostgresJsonQuotes::Default)
    c.report(DiagnosticCode::InvalidQueryShape, origin, "SQL/JSON quotes cannot be specified with an array wrapper");
}
void validateJsonTableColumns(Compilation &c, const ModelStatement &q, const ModelPostgresJsonTable &t) {
  using Kind = JsonTableColumnKind;
  using Format = PostgresJsonFormat;
  using Function = PostgresJsonFunction;
  using Response = PostgresJsonResponse;
  const auto check = [&](const auto &visit, const auto &columns) -> void {
    for (const auto &column : columns) {
      checkStop(c);
      if (column.kind == Kind::Nested) {
        visit(visit, column.children);
        continue;
      }
      if (column.kind == Kind::Ordinality) continue;
      const auto resolved = resolveDeclaredType(column.type, Dialect::PostgreSQL, TypeUse::Declaration);
      const auto &type = resolved.type;
      const bool exists = column.kind == Kind::Exists;
      const bool explicitQuery = column.format != Format::Default ||
          column.quotes != PostgresJsonQuotes::Default || column.wrapper != PostgresJsonWrapper::Default;
      const bool composite = type.arrayDimensions || nativeType(type, "json") ||
                             nativeType(type, "jsonb") || nativeType(type, "record");
      const bool unknownType = !composite && !definitelyKnown(type);
      const auto function = exists ? Function::Exists : explicitQuery || composite || unknownType
                                                    ? Function::Query : Function::Value;
      validateWrapperQuotes(c, column.wrapper, column.quotes, column.origin);
      validateOutputFormat(c, type, column.format, column.type.origin);
      const auto response = [&](const PostgresJsonBehavior &behavior, const char *clause) {
        if (!validResponse(behavior.response, function))
          c.report(DiagnosticCode::InvalidQueryShape, behavior.origin,
                   std::string("invalid ") + clause + " behavior for JSON_TABLE column " + *column.name);
        else if (behavior.fallback)
          validateFallback(c, q, behavior.fallback);
      };
      response(column.onEmpty, "ON EMPTY");
      response(column.onError, "ON ERROR");
    }
  };
  check(check, t.columns);
  const auto response = t.onError.response;
  if (response != Response::Unspecified && response != Response::Error && response != Response::EmptyArray)
    c.report(DiagnosticCode::InvalidQueryShape, t.onError.origin,
             "JSON_TABLE permits ERROR or EMPTY ARRAY for table-level ON ERROR");
}
} // namespace
void validatePostgresJsonSemantics(Compilation &c) {
  using Response = PostgresJsonResponse;
  for (const auto &q : c.model.queries) {
    for (const auto &table : q.tables) {
      if (!table.postgresJsonTable) continue;
      checkStop(c);
      const auto &json = *table.postgresJsonTable;
      validateDocument(c, q, json.document, json.format);
      for (const auto &argument : json.passing)
        validatePassing(c, q, argument.value, argument.declaration.format);
      validateJsonTableColumns(c, q, json);
    }
    for (const auto &e : q.expressions) {
      if (e.postgresJsonPredicate) {
        checkStop(c);
        const auto &input = q.expressions.at(e.operands.front());
        const auto &type = c.model.types.get(input.sqlType);
        const bool knownInput = definitelyKnown(type) || nativeType(type, "uuid");
        if (input.kind == ExprKind::Row || (knownInput && !isText(type) && !isBytea(type) &&
            !nativeType(type, "json") && !nativeType(type, "jsonb")))
          c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                   "IS JSON requires JSON, JSONB, character text or UTF-8 bytea");
      }
      if (!e.postgresJson) continue;
      checkStop(c);
      const auto &json = *e.postgresJson;
      const auto &path = q.expressions.at(e.operands[1]);
      const auto &pathType = c.model.types.get(path.sqlType);
      validateDocument(c, q, e.operands[0], json.inputFormat);
      if (definitelyKnown(pathType) && !isText(pathType) && !nativeType(pathType, "jsonpath"))
        c.report(DiagnosticCode::InvalidQueryShape, path.origin, "SQL/JSON path must be jsonpath or text convertible to jsonpath");
      validateWrapperQuotes(c, json.wrapper, json.quotes, e.origin);
      if (e.castType)
        validateOutputFormat(c, c.model.types.get(e.sqlType), json.outputFormat, e.castType->origin);
      if (!validResponse(json.onEmpty, json.function))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "invalid ON EMPTY behavior for this SQL/JSON function");
      if (!validResponse(json.onError, json.function))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "invalid ON ERROR behavior for this SQL/JSON function");
      for (std::size_t i = 0; i < json.passing.size(); ++i)
        validatePassing(c, q, e.operands[i + 2], json.passing[i].format);
      auto fallback = 2 + json.passing.size();
      if (json.onEmpty == Response::Default && validResponse(json.onEmpty, json.function))
        validateFallback(c, q, e.operands.at(fallback++));
      if (json.onError == Response::Default && validResponse(json.onError, json.function))
        validateFallback(c, q, e.operands.at(fallback));
    }
  }
}
} // namespace quesail::sql::compiler
