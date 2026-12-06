#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <locale>
#include <sstream>

namespace navidog::sql::compiler {
Statement Parser::h2Explain() {
  expect("EXPLAIN");
  const auto offer = [&](std::initializer_list<std::string_view> words) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    for (const auto word : words) nameCompletionProbe_->keywords.emplace_back(word);
  };
  offer({"PLAN FOR", "ANALYZE"});
  auto mode = H2ExplainMode::Plain;
  if (eat("ANALYZE")) {
    mode = H2ExplainMode::Analyze;
  } else if (eat("PLAN")) {
    offer({"FOR"});
    expect("FOR");
    mode = H2ExplainMode::PlanFor;
  }
  offer({"SELECT", "WITH", "TABLE", "VALUES", "INSERT", "UPDATE", "DELETE", "MERGE INTO"});
  if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE") && !at("MERGE"))
    fail("expected a query or data modification after H2 EXPLAIN");
  auto child = statement();
  Statement result;
  result.kind = StatementKind::Explain;
  result.h2Explain = mode;
  result.source = storeQuery(std::move(child));
  return result;
}

const char *h2RowFunctionName(H2RowFunctionKind kind) {
  switch (kind) {
  case H2RowFunctionKind::SystemRange: return "SYSTEM_RANGE";
  case H2RowFunctionKind::GenerateSeries: return "GENERATE_SERIES";
  case H2RowFunctionKind::Unnest: return "UNNEST";
  case H2RowFunctionKind::Table: return "TABLE";
  case H2RowFunctionKind::TableDistinct: return "TABLE_DISTINCT";
  }
  return "";
}

std::optional<H2RowFunctionKind> Parser::h2RowFunctionAhead() const {
  const std::size_t prefix = at(".", 1) ? 2 : 0;
  if (!at("(", prefix + 1)) return {};
  const auto &token = tokens_[cursor_ + prefix];
  if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) return {};
  const auto name = token.kind == TokenKind::Word ? asciiUpper(token.value) : token.value;
  if (name == "SYSTEM_RANGE") return H2RowFunctionKind::SystemRange;
  if (name == "GENERATE_SERIES") return H2RowFunctionKind::GenerateSeries;
  if (!prefix && name == "UNNEST") return H2RowFunctionKind::Unnest;
  if (!prefix && token.kind == TokenKind::Word) {
    if (name == "TABLE") return H2RowFunctionKind::Table;
    if (name == "TABLE_DISTINCT") return H2RowFunctionKind::TableDistinct;
  }
  return {};
}

TableSource Parser::h2RowFunctionSource(JoinKind join, H2RowFunctionKind kind) {
  using Function = H2RowFunctionKind;
  syntaxNode();
  TableSource source;
  source.join = join;
  source.range.begin = current().range.begin;
  auto &function = source.h2RowFunction.emplace();
  function.kind = kind;
  function.origin.begin = source.range.begin;
  if (at(".", 1)) {
    const auto schema = namePart();
    function.rangeSchema = canonicalIdentifier(context_.dialect,
        context_.ast.identifier(schema.identifier), schema.quoted);
    expect(".");
  }
  const auto spelling = take();
  const auto* name = kind == Function::GenerateSeries ? "SYSTEM_RANGE" : h2RowFunctionName(kind);
  source.name.push_back({context_.ast.intern(name), false, spelling.range});
  expect("(");
  if (h2TypedTable(kind)) {
    do {
      if (function.columns.size() >= context_.options.limits.columnsPerQuery)
        fail("H2 typed table column budget exceeded", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) nameCompletionProbe_->h2TypedTableName = true;
      const auto column = namePart();
      if (completionNameAhead()) nameCompletionProbe_->typeName = true;
      auto type = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
      if (completionNameAhead()) {
        nameCompletionProbe_->keywords = {"=", "ARRAY"};
        nameCompletionProbe_->keywordPunctuation = true;
      }
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->h2TypedTableValue = true;
      function.arguments.push_back(expression());
      function.columns.push_back({column, std::move(type), column.range});
    } while (eat(","));
    expect(")");
    if (at("WITH") && at("ORDINALITY", 1))
      fail("H2 TABLE and TABLE_DISTINCT do not accept WITH ORDINALITY");
  } else if (kind == Function::Unnest) {
    do {
      if (function.arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("H2 UNNEST argument budget exceeded", DiagnosticCode::ResourceLimit);
      function.arguments.push_back(expression());
    } while (eat(","));
    expect(")");
    const auto offer = [&](std::string_view keyword) {
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("WITH ORDINALITY");
    if (eat("WITH")) {
      offer("ORDINALITY");
      expect("ORDINALITY");
      function.withOrdinality = true;
    }
  } else {
    function.arguments.push_back(expression());
    expect(",");
    function.arguments.push_back(expression());
    if (eat(",")) function.arguments.push_back(expression());
    expect(")");
    for (const auto argument : function.arguments) requireScalar(argument);
  }
  function.origin.end = previous().range.end;
  source.alias = alias(true);
  if (source.alias && at("(")) columnList(source.columnAliases);
  source.range.end = previous().range.end;
  return source;
}

Statement Parser::h2CallTable() {
  const auto call = take();
  const auto kind = h2RowFunctionAhead();
  if (!kind || !h2TypedTable(*kind)) fail("expected H2 TABLE or TABLE_DISTINCT");
  auto source = h2RowFunctionSource(JoinKind::First, *kind);
  if (source.alias) fail("a CALL table expression does not accept a relation alias");
  Statement result;
  result.kind = StatementKind::Select;
  result.h2TableCall = true;
  Projection projection;
  projection.expression = node({ExprKind::Star, call.range, "", {}, {}});
  result.projections.push_back(std::move(projection));
  const auto origin = source.range;
  result.tables.push_back(std::move(source));
  Relation root;
  root.table = 0;
  root.range = origin;
  result.from = relation(result, std::move(root));
  return result;
}

namespace {
bool h2LiteralList(const ModelExpression &expression) {
  return !expression.query &&
         (expression.kind == ExprKind::ArrayConstructor || expression.kind == ExprKind::Row);
}
std::string_view trimAscii(std::string_view value) {
  while (!value.empty() && static_cast<unsigned char>(value.front()) <= 32) value.remove_prefix(1);
  while (!value.empty() && static_cast<unsigned char>(value.back()) <= 32) value.remove_suffix(1);
  return value;
}
std::size_t h2StringUnits(std::string_view value) {
  std::size_t size = 0;
  for (const unsigned char byte : value) {
    if ((byte & 0xc0) == 0x80) continue;
    size += byte < 0xf0 ? 1 : 2;
  }
  return size;
}
const char *h2TypedCellError(const ModelExpression &cell, const ModelStatement &q, const SqlType &type) {
  if (cell.kind == ExprKind::String) {
    if ((type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter) && type.length) {
      std::string_view value = cell.value;
      if (type.family == TypeFamily::Character)
        while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
      if (h2StringUnits(value) > *type.length) return "string literal exceeds the declared character length";
    }
    if (type.family == TypeFamily::Boolean) {
      const auto text = asciiUpper(trimAscii(cell.value));
      const bool letters = std::all_of(text.begin(), text.end(), [](char ch) { return ch >= 'A' && ch <= 'Z'; });
      if (letters && text != "TRUE" && text != "FALSE" && text != "T" && text != "F" &&
          text != "YES" && text != "NO" && text != "Y" && text != "N")
        return "string literal cannot be converted to BOOLEAN";
    }
  }
  if (type.family != TypeFamily::Integer || !type.bits) return nullptr;
  if (cell.kind == ExprKind::TypedLiteral && cell.castType && cell.castType->name.size() == 1 &&
      asciiUpper(cell.castType->name.front()) == "JSON")
    return "JSON literal cannot be converted to INTEGER";

  const auto *literal = &cell;
  bool negative = false;
  if (cell.kind == ExprKind::Unary && cell.operands.size() == 1 &&
      (cell.value == "+" || cell.value == "-")) {
    literal = &q.expressions.at(cell.operands.front());
    if (literal->kind != ExprKind::Number) return nullptr;
    negative = cell.value == "-";
  }
  const bool string = literal->kind == ExprKind::String;
  if (!string && literal->kind != ExprKind::Number) return nullptr;
  auto text = string ? trimAscii(literal->value) : std::string_view(literal->value);
  if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
    negative = text.front() == '-';
    text.remove_prefix(1);
  }
  if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos) {
    if (string && std::all_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 128; }))
      return "string literal cannot be converted to an integer";
    return nullptr;
  }
  std::uint64_t magnitude = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), magnitude);
  const auto limit = std::uint64_t{1} << (*type.bits - 1);
  if (parsed.ec == std::errc::result_out_of_range || magnitude > limit || (!negative && magnitude == limit))
    return "integer literal exceeds the declared range";
  return nullptr;
}
} // namespace

void validateH2TypedTables(Compilation &c) {
  for (const auto &q : c.model.queries)
    for (const auto &table : q.tables) {
      if (!table.h2RowFunction || !h2TypedTable(table.h2RowFunction->kind)) continue;
      const auto &function = *table.h2RowFunction;
      for (std::size_t i = 0; i < function.columns.size(); ++i) {
        checkStop(c);
        const auto &column = function.columns[i];
        const auto &declaration = *column.type;
        const auto resolved = resolveDeclaredType(declaration, c.model.sourceProfile(), TypeUse::Declaration);
        if (!resolved.error.empty()) continue;
        const auto &value = q.expressions.at(function.arguments.at(i));
        std::vector<std::pair<ExprId, int>> work;
        const auto append = [&](const auto &items, int dimensions) {
          for (const auto id : items) work.emplace_back(id, dimensions);
        };
        const auto dimensions = resolved.type.arrayDimensions;
        if (h2LiteralList(value)) append(value.operands, dimensions);
        else work.emplace_back(function.arguments[i], dimensions);
        while (!work.empty()) {
          checkStop(c);
          const auto [id, remaining] = work.back();
          work.pop_back();
          const auto &cell = q.expressions.at(id);
          if (remaining > 0) {
            if (cell.kind != ExprKind::ArrayConstructor || cell.query) continue;
            const auto index = std::size_t(remaining - 1);
            if (index < declaration.h2ArrayCardinalities.size() && declaration.h2ArrayCardinalities[index] &&
                cell.operands.size() > *declaration.h2ArrayCardinalities[index]) {
              c.report(DiagnosticCode::InvalidQueryShape, cell.origin,
                       column.name + ": array literal exceeds the declared cardinality");
              continue;
            }
            append(cell.operands, remaining - 1);
          } else if (const auto error = h2TypedCellError(cell, q, resolved.type)) {
            c.report(DiagnosticCode::InvalidQueryShape, cell.origin, column.name + ": " + error);
          }
        }
      }
    }
}

Parser::DmlGrammar H2Parser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.leadingWith = false;
  grammar.updateFrom = context_.options.extension == SqlExtension::H2Postgres;
  grammar.deleteFromOptional = context_.options.extension == SqlExtension::H2MsSqlServer;
  grammar.qualifiedAssignment = grammar.updateFrom;
  return grammar;
}

Parser::DdlGrammar H2Parser::ddlGrammar() const {
  DdlGrammar grammar;
  grammar.h2 = true;
  return grammar;
}

bool H2Parser::nameToken() const {
  if (h2MySqlFamilyMode(context_.options.extension)) {
    if (at("INDEX")) return true;
    if (at("KEY")) return false;
  }
  return !at("MINUS") && !at("QUALIFY") && !at("TOP") && !at("ROWNUM") && Parser::nameToken();
}

ExprId H2Parser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[") || at("::")) {
    if (++depth >= context_.options.limits.nesting)
      fail("H2 postfix expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("::")) {
      auto type = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
      Expr cast{ExprKind::Cast, {begin, previous().range.end}, "::", {}, {base}};
      cast.castType = std::move(type);
      base = node(std::move(cast));
    } else {
      take();
      const auto index = expression();
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end},
                   std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
    }
  }
  return base;
}

std::optional<SqlExtension> h2ModeExtension(std::string_view name) {
  const auto mode = asciiUpper(name);
  if (mode == "REGULAR") return SqlExtension::None;
  if (mode == "ORACLE") return SqlExtension::H2Oracle;
  if (mode == "STRICT") return SqlExtension::H2Strict;
  if (mode == "POSTGRESQL") return SqlExtension::H2Postgres;
  if (mode == "MYSQL") return SqlExtension::H2MySql;
  if (mode == "MARIADB") return SqlExtension::H2MariaDb;
  if (mode == "MSSQLSERVER") return SqlExtension::H2MsSqlServer;
  return {};
}

std::string_view h2ModeName(SqlExtension extension) {
  switch (extension) {
  case SqlExtension::None: return "REGULAR";
  case SqlExtension::H2Oracle: return "ORACLE";
  case SqlExtension::H2Strict: return "STRICT";
  case SqlExtension::H2Postgres: return "POSTGRESQL";
  case SqlExtension::H2MySql: return "MYSQL";
  case SqlExtension::H2MariaDb: return "MARIADB";
  case SqlExtension::H2MsSqlServer: return "MSSQLSERVER";
  default: return {};
  }
}

std::optional<Statement> H2Parser::dialectStatement() {
  if (at("REPLACE") && h2MySqlFamilyMode(context_.options.extension)) return h2MergeInto(true);
  if (!at("SET")) return {};
  if (at("MODE", 1)) {
    take();
    take();
    if (!eat("=")) eat("TO");
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"REGULAR", "ORACLE", "STRICT", "POSTGRESQL", "MYSQL", "MARIADB", "MSSQLServer"};
    }
    const auto name = namePart();
    const auto mode = asciiUpper(context_.ast.identifier(name.identifier));
    const auto extension = h2ModeExtension(mode);
    if (!extension) {
      const bool known = mode == "LEGACY" || mode == "DB2" || mode == "DERBY" || mode == "HSQLDB";
      context_.report(known ? DiagnosticCode::UnsupportedSyntax : DiagnosticCode::InvalidQueryShape,
                      name.range, known ? "H2 mode is recognized but has no local profile: " + mode
                                        : "unknown H2 compatibility mode: " + mode);
      throw ParseFailure{};
    }
    Statement statement;
    statement.kind = StatementKind::H2SetMode;
    statement.h2SetMode = H2ModeSetting{*extension, name.range};
    return statement;
  }
  if (!at("SCHEMA", 1)) return {};
  take();
  take();
  Statement statement;
  statement.kind = StatementKind::UseSchema;
  if (current().kind == TokenKind::String) {
    auto schema = take();
    if (schema.value.empty()) fail("H2 schema name must be nonempty");
    statement.useSchema = NamePart{context_.ast.intern(schema.value), true, schema.range};
  } else {
    auto schema = referencedName(NameCompletionKind::Schema);
    if (schema.size() != 1) fail("H2 SET SCHEMA expects an unqualified schema name");
    statement.useSchema = schema.front();
  }
  return statement;
}

ExprId H2Parser::specializedValue() {
  if (const auto &hex = current(); hex.kind == TokenKind::Number &&
      (hex.value.compare(0, 2, "0x") == 0 || hex.value.compare(0, 2, "0X") == 0)) {
    const auto bytes = std::string_view(hex.value).substr(2);
    if (h2MySqlFamilyMode(context_.options.extension) || context_.options.extension == SqlExtension::H2MsSqlServer) {
      const auto written = context_.source.slice(hex.range);
      if (bytes.size() % 2 || written.find('_') != written.npos)
        fail("H2 binary literals require pairs of hexadecimal digits without separators",
             DiagnosticCode::LexicalError);
      take();
      return node({ExprKind::BinaryLiteral, hex.range, asciiUpper(bytes), {}, {}});
    }
    if (bytes.empty()) fail("H2 hexadecimal integers require at least one digit", DiagnosticCode::LexicalError);
  }
  if (h2DuplicateKeyTarget_ && at("VALUES") && at("(", 1)) {
    const auto function = take();
    expect("(");
    noteTableColumn(h2DuplicateKeyTarget_->name);
    const auto name = qualifiedName();
    const auto origin = SourceRange{name.front().range.begin, name.back().range.end};
    expect(")");
    const auto reference = node({ExprKind::Name, origin, {}, name, {}});
    Expr values{ExprKind::Call, {function.range.begin, previous().range.end}, {},
                {{context_.ast.intern("VALUES"), false, function.range}}, {reference}};
    values.h2IncomingValue = true;
    return node(std::move(values));
  }
  if ((at("CURRENT_SCHEMA") || at("ROWNUM")) && !at(".", 1)) {
    const auto name = take();
    if (eat("(")) expect(")");
    Expr call;
    call.kind = ExprKind::Call;
    call.range = {name.range.begin, previous().range.end};
    call.value = "KEYWORD";
    call.name = {{context_.ast.intern(asciiUpper(name.value)), false, name.range}};
    return node(std::move(call));
  }
  if ((at("NEXT") || at("CURRENT")) && at("VALUE", 1) && at("FOR", 2)) {
    const auto next = at("NEXT");
    const auto start = take().range.begin;
    take();
    take();
    auto sequence = referencedName(NameCompletionKind::Sequence);
    if (sequence.size() > 2) fail("H2 sequences allow at most one schema qualifier");
    return node({ExprKind::SequenceValue, {start, previous().range.end},
                 next ? "NEXT VALUE FOR" : "CURRENT VALUE FOR", std::move(sequence), {}});
  }
  if (context_.options.extension != SqlExtension::H2Oracle ||
      (!at("SYSDATE") && !at("SYSTIMESTAMP")) || at(".", 1)) return 0;
  const auto token = take();
  const auto name = asciiUpper(token.value);
  std::vector<ExprId> operands;
  if (eat("(") && !eat(")")) {
    if (name == "SYSDATE") fail("H2 SYSDATE does not accept arguments");
    const auto origin = current().range.begin;
    const bool negative = eat("-");
    if (!negative) eat("+");
    const auto precision = current();
    int value = 0;
    const auto last = precision.value.data() + precision.value.size();
    const auto parsed = std::from_chars(precision.value.data(), last, value);
    if (precision.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != last ||
        value < 0 || value > 9 || (negative && value != 0))
      fail("H2 SYSTIMESTAMP precision must be an integer from 0 through 9");
    take();
    operands.push_back(node({ExprKind::Number, {origin, precision.range.end}, std::to_string(value), {}, {}}));
    expect(")");
  }
  return node({ExprKind::Call, {token.range.begin, previous().range.end},
               {}, {{context_.ast.intern(name), false, token.range}}, std::move(operands)});
}

bool H2Parser::alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &action) {
  if (context_.options.extension != SqlExtension::H2Oracle || !eat("MODIFY")) return false;
  const bool grouped = eat("(");
  if (!grouped) eat("COLUMN");
  if (!grouped && (at("NOT", 1) || at("NULL", 1))) {
    action.name = namePart();
    if (eat("NOT")) {
      expect("NULL");
      action.kind = AlterKind::SetNotNull;
    } else {
      expect("NULL");
      action.kind = AlterKind::DropNotNull;
    }
  } else {
    action.kind = AlterKind::ModifyColumn;
    action.column = columnSpec();
    action.name = action.column->name;
  }
  if (grouped) expect(")");
  return true;
}

bool H2Parser::customInlineIndexAhead(std::size_t offset) const {
  if (!h2MySqlFamilyMode(context_.options.extension) || (!at("INDEX", offset) && !at("KEY", offset)))
    return false;
  if (at("(", offset + 1)) return true;
  if (!at("(", offset + 2)) return false;
  const auto &candidate = tokens_[cursor_ + offset + 1];
  if (candidate.kind == TokenKind::Identifier) return true;
  if (candidate.kind != TokenKind::Word) return false;
  const auto type = catalogTypeFromText(Dialect::H2, candidate.value);
  return !type || (type->family == TypeFamily::Unknown && !type->opaqueName.empty());
}

BasicTableIndex<NamePart> H2Parser::customInlineIndex(const DdlSyntax &owner) {
  BasicTableIndex<NamePart> index;
  index.origin.begin = take().range.begin;
  if (!at("(")) index.name = namePart();
  expect("(");
  do {
    syntaxNode();
    if (index.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("H2 inline index column limit exceeded", DiagnosticCode::ResourceLimit);
    noteTableColumn(owner.name);
    const auto name = namePart();
    auto &key = index.keys.emplace_back();
    key.expression = node({ExprKind::Name, name.range, {}, {name}, {}});
    if (eat("DESC")) key.descending = true;
    else eat("ASC");
    if (eat("NULLS")) {
      if (eat("FIRST")) key.nulls = "FIRST";
      else {
        expect("LAST");
        key.nulls = "LAST";
      }
    }
  } while (eat(","));
  expect(")");
  if (eat("USING")) {
    expect("BTREE");
    index.method = TableIndexMethod::Btree;
  }
  index.origin.end = previous().range.end;
  return index;
}

bool H2Parser::customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (!h2MySqlFamilyMode(context_.options.extension) || constraint.kind != ConstraintKind::Unique)
    return false;
  if (!eat("KEY")) eat("INDEX");
  if (!at("(")) constraint.name = namePart();
  columnList(constraint.columns);
  return true;
}

bool H2Parser::allowsNumericTypeModifier(const BasicTypeSpec<QualifiedName> &type, std::string_view modifier) const {
  if (!h2MySqlFamilyMode(context_.options.extension) || modifier != "UNSIGNED" ||
      type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = context_.ast.identifier(type.name.front().identifier);
  if (asciiUpper(name) == "MEDIUMINT") return true;
  const auto storage = catalogTypeFromText(Dialect::H2, name);
  if (!storage) return false;
  switch (storage->family) {
  case TypeFamily::Integer: case TypeFamily::Boolean: case TypeFamily::Floating:
  case TypeFamily::Numeric: case TypeFamily::Decimal:
    return true;
  default: return false;
  }
}

void H2Parser::dmlTop(Statement &statement) {
  if (context_.options.extension != SqlExtension::H2MsSqlServer || statement.kind == StatementKind::Insert ||
      !eat("TOP")) return;
  if (statement.kind == StatementKind::Update) {
    expect("(");
    statement.limit.count = limitValue();
    expect(")");
  } else {
    statement.limit.count = primary();
    requireScalar(statement.limit.count);
  }
  statement.limit.syntax = LimitSyntax::Top;
}

void H2Parser::dialectTableHints() {
  if (context_.options.extension != SqlExtension::H2MsSqlServer ||
      !at("WITH") || !at("(", 1)) return;
  take();
  expect("(");
  do {
    if (!eat("INDEX")) {
      requireScalar(expression());
    } else if (eat("(")) {
      do { requireScalar(expression()); } while (eat(","));
      expect(")");
    } else {
      expect("=");
      requireScalar(expression());
    }
  } while (eat(","));
  expect(")");
}

void H2Parser::selectPrefix(SelectStatement &statement) {
  distinctOnClause(statement);
  if (!at("TOP")) return;
  if (restrictedH2Mode(context_.options.extension) || context_.options.extension == SqlExtension::H2Postgres ||
      h2MySqlFamilyMode(context_.options.extension))
    fail("TOP is unavailable in this H2 compatibility mode; use FETCH", DiagnosticCode::UnsupportedSyntax);
  take();
  statement.limit.count = limitValue();
  statement.limit.syntax = LimitSyntax::Top;
}

void H2Parser::pagination(SelectStatement &statement) {
  if (!at("LIMIT") && !at("OFFSET") && !at("FETCH")) return;
  if (statement.limit.syntax == LimitSyntax::Top)
    fail("TOP cannot be combined with another row limit");
  if (at("LIMIT")) {
    if (restrictedH2Mode(context_.options.extension) || context_.options.extension == SqlExtension::H2MsSqlServer)
      fail("LIMIT is unavailable in this H2 compatibility mode; use FETCH", DiagnosticCode::UnsupportedSyntax);
    if (at("ALL", 1)) fail("H2 LIMIT requires a row count expression");
    limitOffset(statement, true, false);
    return;
  }
  if (eat("OFFSET")) {
    statement.limit.offset = limitValue();
    statement.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  offsetFetch(statement, false);
}

ExprId H2Parser::limitValue() {
  const auto value = expression();
  requireScalar(value);
  return value;
}

void H2Parser::lockingRead(SelectStatement &statement) {
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), keywords.begin(), keywords.end());
    site.keywordPunctuation = true;
  };
  if (!eat("FOR")) return;
  const auto start = previous().range.begin;
  suggest({"UPDATE"});
  expect("UPDATE");
  RowLockSyntax lock;
  if (eat("OF")) {
    do {
      syntaxNode();
      auto name = qualifiedName();
      if (name.size() > 2) fail("H2 FOR UPDATE OF allows at most one qualifier");
      lock.targets.push_back(std::move(name));
    } while (eat(","));
  }
  suggest({"NOWAIT", "WAIT", "SKIP LOCKED"});
  if (eat("NOWAIT")) {
    lock.wait = RowLockWait::NoWait;
  } else if (eat("SKIP")) {
    suggest({"LOCKED"});
    expect("LOCKED");
    lock.wait = RowLockWait::SkipLocked;
  } else if (eat("WAIT")) {
    if (current().kind != TokenKind::Number)
      fail("H2 WAIT requires a nonnegative numeric literal");
    std::istringstream value(current().value);
    value.imbue(std::locale::classic());
    long double seconds = 0;
    if (!(value >> seconds) || !value.eof() || seconds < 0 || seconds > 2147483.647L)
      fail("H2 WAIT must be between 0 and 2147483.647 seconds");
    lock.waitSeconds = take().value;
  }
  lock.origin = {start, previous().range.end};
  statement.rowLocks.push_back(std::move(lock));
}

std::pair<std::string, int> H2Parser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 70};
  if (at("%")) return {"%", 90};
  if (at("ILIKE")) return {"ILIKE", precedence("ILIKE")};
  return Parser::binaryOperator();
}
} // namespace navidog::sql::compiler
