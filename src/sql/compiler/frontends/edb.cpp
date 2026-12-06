#include "frontends.hpp"

namespace navidog::sql::compiler {

std::optional<Statement> EdbAdvancedServerParser::dialectStatement() {
  if (!at("CREATE") && !at("ALTER") && !at("DROP")) return std::nullopt;
  const bool replace = at("CREATE") && at("OR", 1) && at("REPLACE", 2);
  std::size_t offset = replace ? 3 : 1;
  if ((at("CREATE") || at("DROP")) && at("PACKAGE", offset)) return compatiblePackageStatement();
  if (at("PUBLIC", offset)) ++offset;
  if (at("SYNONYM", offset)) return synonymStatement();
  if (!replace && at("DATABASE", offset) && at("LINK", offset + 1)) return databaseLinkStatement();
  return std::nullopt;
}

Statement EdbAdvancedServerParser::synonymStatement() {
  using Action = OracleSynonymAction;
  auto synonym = std::make_shared<OracleSynonymSyntax>();
  if (eat("CREATE")) {
    if (eat("OR")) {
      expect("REPLACE");
      synonym->replace = true;
    }
  } else if (eat("DROP")) {
    synonym->action = Action::Drop;
  } else {
    expect("ALTER");
    synonym->action = Action::SetOwner;
  }
  synonym->publicSynonym = eat("PUBLIC");
  if (synonym->publicSynonym && synonym->action == Action::SetOwner)
    fail("ALTER SYNONYM addresses public synonyms through the public schema");
  expect("SYNONYM");
  synonym->nameOrigin.begin = current().range.begin;
  synonym->name = qualifiedName(false, synonym->action == Action::Create
      ? NameCompletionKind::None : NameCompletionKind::OracleSynonym);
  synonym->nameOrigin.end = previous().range.end;
  if (synonym->name.size() > (synonym->publicSynonym ? 1u : 2u))
    fail("EDB synonyms accept one schema qualifier, or PUBLIC with an unqualified name");
  if (synonym->action == Action::Create) {
    expect("FOR");
    synonym->targetOrigin.begin = current().range.begin;
    synonym->target = referencedName(NameCompletionKind::OracleSynonymTarget);
    if (synonym->target.size() > 2) fail("an EDB synonym target accepts at most one schema qualifier");
    if (eat("@")) {
      noteReferencedName(NameCompletionKind::OracleDatabaseLink);
      synonym->databaseLink.push_back(namePart());
    }
    synonym->targetOrigin.end = previous().range.end;
  } else if (synonym->action == Action::SetOwner) {
    expect("OWNER");
    expect("TO");
    synonym->newOwner.push_back(namePart());
  }
  if (!at(";") && current().kind != TokenKind::End) fail("unexpected clause in EDB synonym statement");
  Statement statement;
  statement.kind = StatementKind::OracleSynonym;
  statement.oracleSynonym = std::move(synonym);
  return statement;
}

Statement EdbAdvancedServerParser::databaseLinkStatement() {
  using Action = OracleDatabaseLinkAction;
  using Mode = OracleDatabaseLinkMode;
  auto link = std::make_shared<OracleDatabaseLinkSyntax>();
  if (eat("ALTER")) link->action = Action::Alter;
  else if (eat("DROP")) link->action = Action::Drop;
  else expect("CREATE");
  link->publicLink = eat("PUBLIC");
  expect("DATABASE");
  expect("LINK");
  if (link->action == Action::Alter && eat("IF")) {
    expect("EXISTS");
    link->guarded = true;
  }
  if (link->action != Action::Create) noteReferencedName(NameCompletionKind::OracleDatabaseLink);
  const auto name = namePart();
  link->nameOrigin = name.range;
  link->name = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
  if (link->action == Action::Alter && eat("OWNER")) {
    if (link->publicLink || link->guarded)
      fail("ALTER DATABASE LINK OWNER TO does not accept PUBLIC or IF EXISTS");
    expect("TO");
    auto &owner = link->edbOwner.emplace();
    owner.origin.begin = current().range.begin;
    using Owner = EdbDatabaseLinkOwnerKind;
    if (eat("CURRENT_ROLE")) owner.kind = Owner::CurrentRole;
    else if (eat("CURRENT_USER")) owner.kind = Owner::CurrentUser;
    else if (eat("SESSION_USER")) owner.kind = Owner::SessionUser;
    else owner.name = namePart();
    owner.origin.end = previous().range.end;
  } else if (link->action != Action::Drop) {
    const bool changesUser = eat("CONNECT");
    if (link->action == Action::Create && !changesUser) fail("CREATE DATABASE LINK requires CONNECT TO");
    if (changesUser) {
      expect("TO");
      if (link->action == Action::Create && eat("CURRENT_USER")) {
        link->mode = Mode::CurrentUser;
      } else {
        link->mode = Mode::FixedUser;
        auto &identity = link->connection.emplace();
        identity.user = namePart();
        expect("IDENTIFIED");
        expect("BY");
        if (current().kind != TokenKind::String) fail("expected a string literal for the database link password");
        const auto password = take();
        identity.password = OracleDatabaseLinkPassword{password.value, true, password.range};
        identity.origin = {identity.user.range.begin, password.range.end};
      }
    }
    if (eat("USING")) {
      if (eat("POSTGRES_FDW")) link->edbConnector = EdbDatabaseLinkConnector::PostgresFdw;
      else if (eat("OCI") || link->action == Action::Create) link->edbConnector = EdbDatabaseLinkConnector::Oci;
      if (current().kind != TokenKind::String || current().value.empty())
        fail("USING requires a nonempty database link connection string");
      link->service = take().value;
    } else if (link->action == Action::Create || !changesUser) {
      fail("EDB database link requires USING followed by the connection string");
    }
  }
  if (!at(";") && current().kind != TokenKind::End) fail("unexpected clause in EDB database link statement");
  Statement statement;
  statement.kind = StatementKind::OracleDatabaseLink;
  statement.oracleDatabaseLink = std::move(link);
  return statement;
}

Statement EdbAdvancedServerParser::sessionStatement() {
  auto statement = PostgreSQLParser::sessionStatement();
  const auto &original = statement.postgresRuntimeSetting;
  if (!original || original->parameter.size() != 1 || original->action == PgSettingAction::Show)
    return statement;
  const auto &name = original->parameter.front();
  using Setting = EdbCompatibilitySetting;
  auto selected = name == "edb_redwood_date" ? std::optional{Setting::Date}
      : name == "edb_redwood_strings" ? std::optional{Setting::Strings}
      : name == "edb_redwood_greatest_least" ? std::optional{Setting::GreatestLeast}
      : name == "default_with_rowids" ? std::optional{Setting::DefaultWithRowIds}
      : std::nullopt;
  if (!selected) return statement;
  std::optional<bool> value;
  bool valid = original->action == PgSettingAction::Reset;
  if (original->values.size() == 1) {
    const auto &written = original->values.front();
    const auto choice = asciiUpper(written.value);
    if (written.kind == PgSettingValueKind::Default) valid = true;
    else if (written.kind == PgSettingValueKind::Text || written.kind == PgSettingValueKind::Number) {
      if (choice == "TRUE" || choice == "ON" || choice == "YES" || choice == "1") value = true;
      else if (choice == "FALSE" || choice == "OFF" || choice == "NO" || choice == "0") value = false;
      valid = value.has_value();
    }
  }
  if (!valid) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, original->parameterOrigin,
          "EDB compatibility setting requires a Boolean or DEFAULT: " + name});
    return statement;
  }
  auto setting = std::make_shared<PgRuntimeSetting>(*original);
  setting->edbAssignment = PgRuntimeSetting::EdbAssignment{*selected, value};
  statement.postgresRuntimeSetting = std::move(setting);
  return statement;
}

bool EdbAdvancedServerParser::customTableOption(DdlSyntax &ddl) {
  if (!at("WITH") || !at("(", 1)) return false;
  if (!at("ROWIDS", 2)) return false;
  const auto begin = take().range.begin;
  take();
  take();
  if (ddl.edbTableRowIds) fail("EDB WITH (ROWIDS) can be specified only once");
  if (!context_.options.postgresAtLeast(12))
    fail("sequence-backed ROWID requires EDB Postgres Advanced Server 12 or later", DiagnosticCode::UnsupportedVersion);
  bool enabled = true;
  if (eat("=")) {
    if (eat("TRUE") || eat("ON")) enabled = true;
    else if (eat("FALSE") || eat("OFF")) enabled = false;
    else if (current().kind == TokenKind::Number && (current().value == "1" || current().value == "0"))
      enabled = take().value == "1";
    else fail("EDB ROWIDS requires TRUE, ON, 1, FALSE, OFF or 0");
  }
  expect(")");
  ddl.edbTableRowIds = EdbTableRowIds{enabled, SourceRange{begin, previous().range.end}};
  return true;
}

ExprId EdbAdvancedServerParser::specializedValue() {
  const bool implicitCursor = at("SQL");
  const bool splExpression = context_.names.edbSpl && context_.names.environment != SemanticEnvironment::Sql;
  const bool attribute = at("FOUND", 2) || at("NOTFOUND", 2) || at("ROWCOUNT", 2) || at("ISOPEN", 2);
  const bool completing = nameCompletionProbe_ && cursor_ + 2 < tokens_.size() &&
                          tokens_[cursor_ + 2].range.begin == nameCompletionProbe_->offset;
  const bool namedCursor = current().kind == TokenKind::Word || current().kind == TokenKind::Identifier;
  if (at("%", 1) && (attribute || (splExpression && completing)) && (implicitCursor || (splExpression && namedCursor))) {
    const auto begin = current().range.begin;
    NamePart cursor;
    if (implicitCursor) {
      const auto keyword = take();
      cursor = {context_.ast.intern("SQL"), true, keyword.range};
    } else {
      cursor = namePart();
    }
    expect("%");
    if (splExpression && completing)
      nameCompletionProbe_->oracleCursorForAttribute = implicitCursor ? "SQL" :
          canonicalIdentifier(context_.dialect, context_.ast.identifier(cursor.identifier), cursor.quoted);
    if (!attribute) fail("expected FOUND, NOTFOUND, ROWCOUNT or ISOPEN after the SPL cursor's %");
    const auto suffix = take();
    const SourceRange range{begin, suffix.range.end};
    if (!splExpression) {
      context_.report(DiagnosticCode::InvalidQueryShape, range,
                      "implicit cursor attributes are available only in EDB SPL expressions");
      throw ParseFailure{};
    }
    return node({ExprKind::OracleCursorAttribute, range, asciiUpper(suffix.value), {cursor}, {}});
  }
  if (at("SYSDATE") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    Expr call;
    call.kind = ExprKind::Call;
    call.range = token.range;
    call.name.push_back({context_.ast.intern("sysdate"), false, token.range});
    return node(std::move(call));
  }
  return 0;
}

bool EdbAdvancedServerParser::bareProjectionAliasToken() const {
  return !at("FINAL") && PostgreSQLParser::bareProjectionAliasToken();
}

bool EdbAdvancedServerParser::customAliasBoundary() const {
  return (at("START") && at("WITH", 1)) || (at("CONNECT") && at("BY", 1));
}

void EdbAdvancedServerParser::hierarchyClause(SelectStatement &select) {
  if (!customAliasBoundary()) return;
  auto &tree = select.hierarchy.emplace();
  const auto condition = [&](std::string_view keyword, ExprId &value, SourceRange &origin) {
    const auto start = previous().range.begin;
    expect(keyword);
    if (keyword == "BY") {
      tree.noCycle = eat("NOCYCLE");
      if (tree.noCycle && at("NOCYCLE")) fail("duplicate NOCYCLE in CONNECT BY");
    }
    value = expression();
    requireScalar(value);
    origin = {start, previous().range.end};
  };
  if (eat("START")) condition("WITH", tree.startWith, tree.startWithRange);
  if (eat("CONNECT")) condition("BY", tree.connectBy, tree.connectByRange);
  if (customAliasBoundary()) fail("EDB hierarchical queries accept one START WITH before one CONNECT BY");
  if (at("WHERE")) fail("WHERE precedes START WITH and CONNECT BY in EDB");
  if (at("ORDER") && at("SIBLINGS", 1)) orderBy(select);
}

std::pair<std::string, int> EdbAdvancedServerParser::binaryOperator() const {
  if (at("**") || at("^")) return {current().value, 100};
  return PostgreSQLParser::binaryOperator();
}

void EdbAdvancedServerParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "LONG") return;
  if (eat("RAW") || eat("VARCHAR")) {
    type.modifiers.push_back(asciiUpper(previous().value));
    type.origin.end = previous().range.end;
  }
}
} // namespace navidog::sql::compiler
