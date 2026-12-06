#include "frontends.hpp"

#include <algorithm>

namespace navidog::sql::compiler {
namespace {
BasicMppTableLayout<NamePart> &mppLayout(DdlSyntax &ddl, std::size_t start) {
  if (!ddl.mppLayout) {
    ddl.mppLayout.emplace();
    ddl.mppLayout->origin.begin = start;
  }
  return *ddl.mppLayout;
}
}

bool InformixParser::validInformixDatabaseName(std::string_view name) const {
  const auto alphabetic = [](unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch >= 128;
  };
  return !name.empty() && name.size() <= 128 && alphabetic(static_cast<unsigned char>(name.front())) &&
      std::all_of(name.begin() + 1, name.end(), [&](unsigned char ch) {
        return alphabetic(ch) || (ch >= '0' && ch <= '9') || ch == '_';
      });
}

std::optional<Statement> InformixParser::dialectStatement() {
  const bool close = at("CLOSE") && at("DATABASE", 1);
  if (!close && !at("DATABASE")) {
    if (at("CLOSE") && nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
        tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
      nameCompletionProbe_->keywords.emplace_back("DATABASE");
    return {};
  }
  const auto begin = take().range.begin;
  InformixDatabaseSession session;
  session.close = close;
  const bool gbase = context_.options.extension == SqlExtension::GBase8s;
  if (close) {
    expect("DATABASE");
    if (current().kind != TokenKind::End && !at(";")) fail("CLOSE DATABASE does not accept a database name");
  } else {
    const auto nameBegin = current().range.begin;
    if (current().kind == TokenKind::String ||
        (current().kind == TokenKind::Identifier && current().value.compare(0, 2, "//") == 0)) {
      const auto token = take();
      const std::string_view literal = token.value;
      session.quoted = true;
      session.path = literal.compare(0, 2, "//") == 0;
      if (session.path) {
        const auto path = literal.substr(2);
        const auto slash = path.find('/');
        if (slash == std::string_view::npos)
          fail("database path requires //server/database");
        session.server = path.substr(0, slash);
        session.database = path.substr(slash + 1);
        if (!validInformixDatabaseName(session.server))
          fail("database path requires a valid server name");
      } else if (gbase) {
        session.database = literal;
      } else {
        fail("quoted Informix database names require //server/database form");
      }
    } else {
      noteReferencedName(NameCompletionKind::Database);
      const auto database = namePart();
      if (database.quoted) fail("database name cannot be a delimited identifier");
      session.database = context_.ast.identifier(database.identifier);
      if (at("@")) {
        const auto separator = take();
        if (!gbase && (database.range.end != separator.range.begin || separator.range.end != current().range.begin))
          fail("Informix database and server names must be adjacent to @");
        const auto server = namePart();
        session.server = context_.ast.identifier(server.identifier);
        if (server.quoted || !validInformixDatabaseName(session.server))
          fail("DATABASE requires an undelimited server name of at most 128 bytes");
      }
    }
    if (!validInformixDatabaseName(session.database))
      fail("DATABASE requires a name of at most 128 bytes");
    if (!gbase && session.server.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
      fail("Informix DATABASE requires a lowercase server name");
    session.nameOrigin = {nameBegin, previous().range.end};
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("EXCLUSIVE");
    session.exclusive = eat("EXCLUSIVE");
    if (session.exclusive && at("EXCLUSIVE")) fail("duplicate DATABASE EXCLUSIVE option");
  }
  session.origin = {begin, previous().range.end};
  Statement s;
  s.kind = StatementKind::InformixDatabaseSession;
  s.informixDatabaseSession = std::make_shared<const InformixDatabaseSession>(std::move(session));
  return s;
}

bool InformixParser::nameToken() const {
  if (at("FIRST") || at("SKIP") || at("LIMIT")) {
    if (cursor_ + 1 >= tokens_.size()) return true;
    const auto following = tokens_[cursor_ + 1].kind;
    return following != TokenKind::Number && following != TokenKind::Parameter;
  }
  return Parser::nameToken();
}

bool InformixParser::informixLocationAhead() const {
  return at("@") || (nameToken() && (at("@", 1) || at(":", 1)));
}

BasicInformixRelationLocation<NamePart> InformixParser::informixLocation() {
  BasicInformixRelationLocation<NamePart> location;
  location.origin.begin = current().range.begin;
  const bool gbase = context_.options.extension == SqlExtension::GBase8s;
  if (!at("@")) {
    location.database = namePart();
    const auto spelling = context_.ast.identifier(location.database->identifier);
    if (location.database->quoted || spelling.size() > 128)
      fail("Informix database qualifiers require an undelimited name of at most 128 bytes");
  } else if (gbase) {
    fail("GBase 8s requires the database name before @");
  }
  if (at("@")) {
    const auto separator = take();
    if (!gbase && ((location.database && location.database->range.end != separator.range.begin) ||
                   separator.range.end != current().range.begin))
      fail("Informix database and server names must be adjacent to @");
    location.server = namePart();
    const auto spelling = context_.ast.identifier(location.server->identifier);
    if (location.server->quoted || spelling.size() > 128 ||
        (!gbase && spelling.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos))
      fail(gbase ? "GBase 8s requires an undelimited server name of at most 128 bytes"
                 : "Informix requires a lowercase undelimited server name of at most 128 bytes");
  }
  expect(":");
  return location;
}

void InformixParser::namedTableReference(TableSource &source, bool wildcard, NameCompletionKind role) {
  if (!informixLocationAhead()) {
    Parser::namedTableReference(source, wildcard, role);
    return;
  }
  auto location = informixLocation();
  if (completionNameAhead()) {
    nameCompletionProbe_->informixRemoteRelation = location.server.has_value();
    if (location.database)
      nameCompletionProbe_->informixDatabase = canonicalIdentifier(
          context_.dialect, context_.ast.identifier(location.database->identifier), false);
  }
  source.name = qualifiedName(wildcard, role);
  if (source.name.size() > 2)
    fail("Informix table references allow one owner after the database qualifier");
  location.origin.end = source.name.back().range.end;
  source.informixLocation = std::make_shared<const decltype(location)>(std::move(location));
}

ExprId InformixParser::specializedValue() {
  if (!(at(":", 1) && at(".", 3)) &&
      !(at("@") && at(":", 2) && at(".", 4)) &&
      !(at("@", 1) && at(":", 3) && at(".", 5)))
    return 0;
  if (!informixLocationAhead()) return 0;
  auto location = informixLocation();
  Expr value;
  value.name = qualifiedName(true, NameCompletionKind::None);
  if (value.name.size() < 2 || value.name.size() > 3)
    fail("Informix qualified columns require a table and at most one owner");
  value.kind = context_.ast.identifier(value.name.back().identifier) == "*" && !value.name.back().quoted
      ? ExprKind::Star : ExprKind::Name;
  location.origin.end = value.name.back().range.end;
  value.range = location.origin;
  value.informixLocation = std::make_shared<const decltype(location)>(std::move(location));
  return node(std::move(value));
}

void InformixParser::selectBeforeQuantifier(SelectStatement &query) {
  const auto bound = [&](std::size_t offset) {
    if (cursor_ + offset >= tokens_.size()) return false;
    const auto kind = tokens_[cursor_ + offset].kind;
    return kind == TokenKind::Number || kind == TokenKind::Parameter;
  };
  if (at("SKIP") && bound(1)) {
    take();
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::InformixProjection;
  }
  if ((at("FIRST") || at("LIMIT")) && bound(1)) {
    take();
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::InformixProjection;
  }
}

void InformixParser::pagination(SelectStatement &query) {
  if (!eat("LIMIT")) return;
  if (query.limit.count)
    fail("Informix SELECT already has a row limit", DiagnosticCode::InvalidQueryShape);
  query.limit.count = limitValue();
  if (query.limit.syntax == LimitSyntax::None) query.limit.syntax = LimitSyntax::LimitOffset;
}

bool InformixParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("WITH") || !at("NO", 1) || !at("LOG", 2)) return false;
  if (!ddl.temporary)
    fail("Informix WITH NO LOG requires a temporary table", DiagnosticCode::InvalidQueryShape);
  if (ddl.informixNoLog) fail("duplicate Informix WITH NO LOG");
  const auto begin = take().range.begin;
  expect("NO");
  expect("LOG");
  ddl.informixNoLog = SourceRange{begin, previous().range.end};
  return true;
}

void VerticaParser::pagination(SelectStatement &query) {
  const auto begin = current().range.begin;
  limitOffset(query, false, true);
  if (!eat("OVER")) return;
  if (!query.limit.count || query.limit.offset)
    fail("Vertica LIMIT OVER requires a row count and no OFFSET", DiagnosticCode::InvalidQueryShape);
  GroupedRowLimit grouped;
  grouped.count = query.limit.count;
  expect("(");
  expect("PARTITION");
  expect("BY");
  do {
    if (grouped.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("window partition key limit exceeded", DiagnosticCode::ResourceLimit);
    const auto key = expression();
    requireScalar(key);
    grouped.keys.push_back(key);
  } while (eat(","));
  expect("ORDER");
  expect("BY");
  do {
    if (grouped.order.size() >= context_.options.limits.columnsPerQuery)
      fail("window partition order limit exceeded", DiagnosticCode::ResourceLimit);
    grouped.order.push_back(orderItem());
  } while (eat(","));
  expect(")");
  if (at("OFFSET"))
    fail("Vertica LIMIT OVER does not accept OFFSET", DiagnosticCode::InvalidQueryShape);
  grouped.origin = {begin, previous().range.end};
  query.limitBy = std::move(grouped);
  query.limit = {};
}

bool VerticaParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("ORDER") || at("SEGMENTED") || at("UNSEGMENTED"))) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  if (eat("ORDER")) {
    if (!layout.sortColumns.empty()) fail("duplicate Vertica table ORDER BY");
    expect("BY");
    do {
      if (layout.sortColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("table sorting key limit exceeded", DiagnosticCode::ResourceLimit);
      layout.sortColumns.push_back(namePart());
    } while (eat(","));
  } else {
    if (layout.segmentation || layout.replicated) fail("duplicate Vertica segmentation option");
    if (eat("UNSEGMENTED")) {
      layout.replicated = true;
    } else {
      expect("SEGMENTED");
      expect("BY");
      layout.segmentation = expression();
      requireScalar(layout.segmentation);
    }
    expect("ALL");
    expect("NODES");
  }
  layout.origin.end = previous().range.end;
  return true;
}

ExprId VerticaParser::postfix(ExprId value) {
  while (eat("::")) value = castType(value, context_.ast.expression(value).range.begin);
  return Parser::postfix(value);
}

void TeradataParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  query.limit.count = limitValue();
  if (eat("WITH")) {
    expect("TIES");
    query.limit.withTies = true;
  }
  query.limit.syntax = LimitSyntax::Top;
}

void TeradataParser::tableStorePrefix(DdlSyntax &ddl) {
  if ((at("SET") || at("MULTISET")) && (at("TABLE", 1) || at("GLOBAL", 1) || at("VOLATILE", 1))) {
    ddl.teradataMultiset = at("MULTISET");
    take();
  }
  if (at("GLOBAL") && at("TEMPORARY", 1) && at("TABLE", 2)) {
    take();
    take();
    ddl.temporary = ddl.globalTemporary = true;
  } else if (at("VOLATILE") && at("TABLE", 1)) {
    take();
    ddl.temporary = true;
  }
}

bool TeradataParser::ctasColumnListAhead() const {
  if (!at("(")) return false;
  std::size_t depth = 0;
  for (std::size_t i = cursor_; i < tokens_.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (token.kind == TokenKind::End || (token.kind == TokenKind::Symbol && token.value == ";")) return false;
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(") ++depth;
    if (token.value == ")" && --depth == 0)
      return i + 1 < tokens_.size() && tokens_[i + 1].kind == TokenKind::Word &&
          asciiUpper(tokens_[i + 1].value) == "AS";
  }
  return false;
}

bool TeradataParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("AS") && !ctasColumnListAhead())) return false;
  if (at("(")) columnList(ddl.columns);
  auto &ctas = ddl.teradataCtas.emplace();
  ctas.origin.begin = current().range.begin;
  expect("AS");
  ctas.sourceOrigin.begin = current().range.begin;
  if (eat("(")) {
    statement.source = storeQuery(select(false, true));
    expect(")");
  } else {
    ctas.tableSource = true;
    TableSource table;
    table.range.begin = current().range.begin;
    table.name = referencedName(NameCompletionKind::Relation);
    table.range.end = previous().range.end;
    if (table.name.size() > 2) fail("Teradata CTAS source tables allow at most a database or user qualifier");
    SelectStatement source;
    source.kind = StatementKind::Select;
    source.range = table.range;
    Relation leaf;
    leaf.range = table.range;
    source.tables.push_back(std::move(table));
    source.from = relation(source, std::move(leaf));
    Projection originalColumns;
    originalColumns.expression = node({ExprKind::Star, source.range, {}, {}, {}});
    source.projections.push_back(std::move(originalColumns));
    statement.source = storeQuery(std::move(source));
  }
  ctas.sourceOrigin.end = previous().range.end;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH DATA", "WITH NO DATA"};
  ctas.dataOrigin.begin = current().range.begin;
  expect("WITH");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"DATA", "NO DATA"};
  ddl.withNoData = eat("NO");
  if (ddl.withNoData && completionNameAhead()) nameCompletionProbe_->keywords = {"DATA"};
  expect("DATA");
  ctas.dataOrigin.end = previous().range.end;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"AND STATISTICS", "AND NO STATISTICS", "PRIMARY INDEX", "NO PRIMARY INDEX"};
  if (eat("AND")) {
    ctas.statisticsOrigin.begin = previous().range.begin;
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"STATISTICS", "NO STATISTICS"};
    if (eat("NO")) {
      ctas.statistics = TeradataCtasStatistics::Omit;
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"STATISTICS"};
    } else {
      ctas.statistics = ddl.withNoData ? TeradataCtasStatistics::EmptyHistograms : TeradataCtasStatistics::Copy;
    }
    expect("STATISTICS");
    ctas.statisticsOrigin.end = previous().range.end;
    if (at("AND")) fail("duplicate Teradata CTAS statistics clause");
  }
  ctas.origin.end = previous().range.end;
  if (eat(",") && !(at("PRIMARY") || at("NO") || at("UNIQUE")))
    fail("Teradata expects an index definition after ','");
  tableOptions(ddl);
  return true;
}

bool TeradataParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("ON") && at("COMMIT", 1)) {
    if (!ddl.onCommit.empty()) fail("duplicate Teradata ON COMMIT clause");
    take();
    take();
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"DELETE ROWS", "PRESERVE ROWS"};
    if (eat("DELETE")) ddl.onCommit = "DELETE ROWS";
    else {
      expect("PRESERVE");
      ddl.onCommit = "PRESERVE ROWS";
    }
    expect("ROWS");
    return true;
  }
  if (!((at("PRIMARY") && at("INDEX", 1)) ||
        ((at("NO") || at("UNIQUE")) && at("PRIMARY", 1) && at("INDEX", 2)))) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  if (layout.primaryIndex) fail("duplicate Teradata primary index clause");
  const bool none = eat("NO");
  const bool unique = !none && eat("UNIQUE");
  expect("PRIMARY");
  expect("INDEX");
  layout.primaryIndex = none ? TeradataPrimaryIndex::None
      : unique ? TeradataPrimaryIndex::Unique : TeradataPrimaryIndex::NonUnique;
  if (!none) {
    if (!at("(")) layout.primaryIndexName = namePart();
    columnList(layout.distributionColumns);
  }
  layout.origin.end = previous().range.end;
  return true;
}

bool ExasolParser::nameToken() const {
  return !at("PREFERRING") && !at("HIGH") && !at("LOW") && !at("INVERSE") &&
      !at("PLUS") && !at("PRIOR") && Parser::nameToken();
}

ExprId ExasolParser::specializedValue() {
  if (at("LOCAL") && at(".", 1)) {
    const auto begin = take().range.begin;
    expect(".");
    const auto alias = namePart();
    Expr result;
    result.kind = ExprKind::Name;
    result.range = {begin, alias.range.end};
    result.name.push_back(alias);
    result.exasolLocalAlias = alias.range;
    return node(std::move(result));
  }
  if (!at(".", 1) && !at("(", 1) &&
      (at("LEVEL") || at("CONNECT_BY_ISLEAF") || at("CONNECT_BY_ISCYCLE"))) {
    const auto token = take();
    return node({ExprKind::HierarchyValue, token.range, asciiUpper(token.value), {}, {}});
  }
  if (at("PREFERRING") || at("HIGH") || at("LOW") || at("INVERSE") || at("PLUS") || at("PRIOR"))
    fail("quote this reserved Exasol keyword to use it as an identifier");
  return 0;
}

bool ExasolParser::hierarchyAhead() const {
  return (at("CONNECT") && at("BY", 1)) || (at("START") && at("WITH", 1));
}

bool ExasolParser::customAliasBoundary() const {
  return at("PREFERRING") || hierarchyAhead() ||
      (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin);
}

bool ExasolParser::allowsImplicitSelectSource() const {
  const auto &version = context_.options.nativeProductVersion;
  return !version || (version->major < 8 ? version->couldMeet(7, 1, 21) : version->couldMeet(8, 9));
}

void ExasolParser::hierarchyClause(SelectStatement &select) {
  const bool supported = select.from || allowsImplicitSelectSource();
  const auto completeClauses = [&](const OracleHierarchy *tree) {
    if (!supported || !completionNameAhead()) return;
    if (!tree || !tree->startWith) nameCompletionProbe_->keywords.emplace_back("START WITH");
    if (!tree || !tree->connectBy) nameCompletionProbe_->keywords.emplace_back("CONNECT BY");
  };
  const auto completeSecondWord = [&] {
    if (!supported || !nameCompletionProbe_ || cursor_ + 1 >= tokens_.size() ||
        tokens_[cursor_ + 1].range.begin != nameCompletionProbe_->offset) return;
    if (at("START")) nameCompletionProbe_->keywords.emplace_back("WITH");
    if (at("CONNECT")) nameCompletionProbe_->keywords.emplace_back("BY");
  };
  if (!hierarchyAhead()) {
    completeClauses(nullptr);
    completeSecondWord();
    return;
  }
  if (!supported)
    fail("FROM-less CONNECT BY requires Exasol 7.1.21 or 8.9.0 or later", DiagnosticCode::UnsupportedVersion);
  auto &tree = select.hierarchy.emplace();
  while (hierarchyAhead()) {
    const auto keyword = take();
    const bool start = asciiUpper(keyword.value) == "START";
    auto &predicate = start ? tree.startWith : tree.connectBy;
    if (predicate) fail(start ? "duplicate Exasol START WITH" : "duplicate Exasol CONNECT BY");
    expect(start ? "WITH" : "BY");
    if (!start) {
      if (completionNameAhead()) nameCompletionProbe_->expressionKeywords.emplace_back("NOCYCLE");
      tree.noCycle = eat("NOCYCLE");
    }
    predicate = expression();
    requireScalar(predicate);
    auto &origin = start ? tree.startWithRange : tree.connectByRange;
    origin = {keyword.range.begin, previous().range.end};
  }
  completeClauses(&tree);
  completeSecondWord();
  if (at("WHERE")) fail("Exasol WHERE must precede START WITH and CONNECT BY");
}

bool ExasolParser::preferenceGroup() {
  if (!at("(")) return false;
  if (skylineParenEnds_.empty()) {
    skylineParenEnds_.resize(tokens_.size());
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < tokens_.size(); ++i) {
      if ((i & 255u) == 0) checkStop(context_);
      const auto &token = tokens_[i];
      if (token.kind != TokenKind::Symbol) continue;
      if (token.value == "(") stack.push_back(i);
      if (token.value == ")" && !stack.empty()) {
        skylineParenEnds_[stack.back()] = i;
        stack.pop_back();
      }
      if (token.value == ";") stack.clear();
    }
  }
  const auto end = skylineParenEnds_[cursor_];
  if (!end) return true;
  const auto next = end + 1 - cursor_;
  // A scalar operator following the close parenthesis makes this a predicate
  // that starts with a parenthesized expression, rather than a preference group.
  for (const auto *op : {"+", "-", "*", "/", "||", "=", "<>", "!=", "<", "<=", ">", ">=",
                         "AND", "OR", "IS", "BETWEEN", "IN", "LIKE", "NOT"})
    if (at(op, next)) return false;
  return true;
}

std::size_t ExasolParser::preferenceTerm(ExasolSkyline &skyline, unsigned precedence, std::size_t depth) {
  using Kind = ExasolPreferenceKind;
  if (depth >= context_.options.limits.nesting)
    fail("Exasol preference expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
  const auto add = [&](ExasolSkyline::Term term) {
    syntaxNode();
    skyline.terms.push_back(std::move(term));
    return skyline.terms.size();
  };
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
  };
  offer({"HIGH", "LOW", "INVERSE"});
  const auto begin = current().range.begin;
  ExasolSkyline::Term term{Kind::Predicate, 0, 0, 0, {begin, begin}};
  if (at("INVERSE") || preferenceGroup()) {
    term.kind = eat("INVERSE") ? Kind::Inverse : Kind::Group;
    expect("(");
    term.left = preferenceTerm(skyline, 0, depth + 1);
    expect(")");
  } else {
    if (eat("HIGH")) term.kind = Kind::High;
    else if (eat("LOW")) term.kind = Kind::Low;
    if (completionNameAhead()) nameCompletionProbe_->exasolPreferenceExpression = true;
    term.expression = expression();
    requireScalar(term.expression);
  }
  term.origin.end = previous().range.end;
  auto left = add(std::move(term));
  for (;;) {
    offer({"PLUS", "PRIOR TO"});
    const bool plus = at("PLUS");
    const unsigned next = plus ? 2 : at("PRIOR") ? 1 : 0;
    if (!next || next < precedence) break;
    take();
    if (!plus) {
      offer({"TO"});
      expect("TO");
    }
    const auto right = preferenceTerm(skyline, next + 1, depth + 1);
    left = add({plus ? Kind::Plus : Kind::PriorTo, 0, left, right,
                {begin, skyline.terms[right - 1].origin.end}});
  }
  return left;
}

void ExasolParser::rowPreferenceClause(Statement &query) {
  if (query.kind != StatementKind::Select && query.kind != StatementKind::Update &&
      query.kind != StatementKind::Delete) return;
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("PREFERRING");
  if (!eat("PREFERRING")) return;
  const auto begin = previous().range.begin;
  if (query.kind == StatementKind::Select && !query.from && !allowsImplicitSelectSource())
    fail("FROM-less PREFERRING requires Exasol 7.1.21 or 8.9.0 or later", DiagnosticCode::UnsupportedVersion);
  auto skyline = std::make_shared<ExasolSkyline>();
  skyline->root = preferenceTerm(*skyline, 0, 0);
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("PARTITION BY");
  if (eat("PARTITION")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("BY");
    expect("BY");
    do {
      if (skyline->partitionBy.size() >= context_.options.limits.columnsPerQuery)
        fail("Exasol preference partition key limit exceeded", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) nameCompletionProbe_->exasolPreferenceExpression = true;
      const auto key = expression();
      requireScalar(key);
      skyline->partitionBy.push_back(key);
    } while (eat(","));
  }
  skyline->origin = {begin, previous().range.end};
  query.exasolSkyline = std::move(skyline);
  if (at("PREFERRING")) fail("duplicate Exasol PREFERRING clause");
}

void ExasolParser::selectAfterBody(SelectStatement &) {
  if (hierarchyAhead()) fail("Exasol START WITH and CONNECT BY must precede PREFERRING, GROUP BY, HAVING and WINDOW");
  if (at("PREFERRING")) fail("Exasol PREFERRING must precede GROUP BY, HAVING and WINDOW clauses");
}

void ExasolParser::pagination(SelectStatement &query) {
  if (at("PREFERRING")) fail("Exasol PREFERRING must precede ORDER BY and LIMIT");
  limitOffset(query, true, false);
  if (at("PREFERRING")) fail("Exasol PREFERRING must precede ORDER BY and LIMIT");
}

bool ExasolParser::customTableElement(DdlSyntax &ddl) {
  if (!(at("DISTRIBUTE") || at("PARTITION")) || !at("BY", 1)) return false;
  auto &layout = mppLayout(ddl, current().range.begin);
  const bool distribute = eat("DISTRIBUTE");
  if (!distribute) expect("PARTITION");
  expect("BY");
  auto &columns = distribute ? layout.distributionColumns : layout.partitionColumns;
  if (!columns.empty()) fail("duplicate Exasol table placement clause");
  do {
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("table placement key limit exceeded", DiagnosticCode::ResourceLimit);
    columns.push_back(namePart());
    if (!at(",") || (at("DISTRIBUTE", 1) || at("PARTITION", 1))) break;
    take();
  } while (true);
  layout.origin.end = previous().range.end;
  return true;
}

std::string_view exasolProjectionName(const ModelProjection &projection, const ModelExpression &expression) {
  if (!projection.alias.empty()) return projection.alias;
  if (expression.kind == ExprKind::Name && !expression.name.empty() && !expression.exasolLocalAlias)
    return expression.name.back();
  return {};
}

void bindExasolLocalAliases(Compilation &c, ModelStatement &query) {
  std::vector<ExprId> references;
  for (ExprId id = 1; id < query.expressions.size(); ++id) {
    if ((id & 255u) == 0) checkStop(c);
    if (query.expressions[id].exasolLocalAlias) references.push_back(id);
  }
  if (references.empty()) return;
  if (query.kind != StatementKind::Select) {
    for (const auto id : references)
      c.report(DiagnosticCode::InvalidQueryShape, *query.expressions[id].exasolLocalAlias,
               "Exasol LOCAL aliases belong to a SELECT query block");
    return;
  }

  const auto count = query.projections.size();
  std::unordered_map<std::string_view, std::size_t> aliases;
  bool containsWildcard = false;
  for (std::size_t i = 0; i < count; ++i) {
    checkStop(c);
    const auto &projection = query.projections[i];
    const auto &value = query.expressions.at(projection.expression);
    containsWildcard |= value.kind == ExprKind::Star;
    const auto name = exasolProjectionName(projection, value);
    if (name.empty()) continue;
    const auto [position, inserted] = aliases.emplace(name, i);
    if (!inserted) position->second = count;
  }
  for (const auto id : references) {
    checkStop(c);
    auto &expression = query.expressions.at(id);
    const auto &name = expression.name.front();
    const auto found = aliases.find(name);
    if (found == aliases.end()) {
      if (!containsWildcard)
        c.report(DiagnosticCode::UnknownColumn, *expression.exasolLocalAlias,
                 "unknown Exasol LOCAL alias in this SELECT: " + name);
    } else if (found->second == count) {
      c.report(DiagnosticCode::AmbiguousColumn, *expression.exasolLocalAlias,
               "ambiguous Exasol LOCAL alias: " + name);
    } else {
      expression.outputColumn = found->second;
    }
  }

  // The syntax tree is acyclic. Only edges introduced by binding a LOCAL
  // reference can form a cycle, so collect those edges without expanding aliases.
  std::vector<std::vector<ExprId>> dependencies(count);
  std::vector<std::size_t> visited(query.expressions.size());
  for (std::size_t i = 0; i < count; ++i) {
    std::vector<ExprId> work{query.projections[i].expression};
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      if (!id || visited[id] == i + 1) continue;
      visited[id] = i + 1;
      const auto &expression = query.expressions[id];
      if (expression.exasolLocalAlias && expression.outputColumn)
        dependencies[i].push_back(id);
      work.insert(work.end(), expression.operands.begin(), expression.operands.end());
    }
  }
  enum class State { New, Visiting, Done };
  std::vector<State> states(count);
  struct Frame {
    std::size_t projection, next;
  };
  for (std::size_t i = 0; i < count; ++i) {
    if (states[i] != State::New) continue;
    std::vector<Frame> work{{i, 0}};
    states[i] = State::Visiting;
    while (!work.empty()) {
      checkStop(c);
      auto &step = work.back();
      const auto &edges = dependencies[step.projection];
      if (step.next == edges.size()) {
        states[step.projection] = State::Done;
        work.pop_back();
        continue;
      }
      auto &reference = query.expressions.at(edges[step.next++]);
      if (!reference.outputColumn) continue;
      const auto target = *reference.outputColumn;
      if (states[target] == State::Visiting) {
        c.report(DiagnosticCode::InvalidQueryShape, *reference.exasolLocalAlias,
                 "cyclic Exasol LOCAL alias: " + reference.name.front());
        reference.outputColumn.reset();
      } else if (states[target] == State::New) {
        states[target] = State::Visiting;
        work.push_back({target, 0});
      }
    }
  }
}

} // namespace navidog::sql::compiler
