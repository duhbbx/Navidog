#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>
namespace navidog::sql::compiler {
ExprId OracleParser::postfix(ExprId base) {
  if (context_.options.extension != SqlExtension::None || !context_.names.oraclePlSql)
    return base;
  const auto kind = context_.ast.expression(base).kind;
  if (kind != ExprKind::Call) return base;
  const auto begin = context_.ast.expression(base).range.begin;
  for (std::size_t depth = 0; at(".") || at("("); ++depth) {
    if (depth >= context_.options.limits.nesting)
      fail("PL/SQL collection access exceeds the expression depth limit", DiagnosticCode::ResourceLimit);
    if (eat(".")) {
      auto field = namePart(true);
      base = node({ExprKind::OracleRecordField, {begin, field.range.end}, {}, {field}, {base}});
    } else {
      expect("(");
      const auto index = expression();
      requireScalar(index);
      expect(")");
      base = node({ExprKind::OracleNestedCollectionElement, {begin, previous().range.end}, {}, {}, {base, index}});
    }
  }
  return base;
}
ExprId Parser::oracleListAgg(QualifiedName name, std::size_t begin) {
  auto syntax = std::make_shared<OracleListAgg>();
  const bool distinct = eat("DISTINCT");
  if (!distinct) eat("ALL");
  const auto value = [&]() {
    const auto id = expression();
    requireScalar(id);
    if (context_.ast.expression(id).kind == ExprKind::Star)
      fail("LISTAGG requires an expression instead of a wildcard");
    return id;
  };
  std::vector<ExprId> operands{value()};
  if (eat(",")) operands.push_back(value());
  syntax->arguments = operands.size();
  if (eat("ON")) {
    syntax->overflowRange.begin = previous().range.begin;
    expect("OVERFLOW");
    if (eat("ERROR")) syntax->overflow = ListAggOverflow::Error;
    else {
      expect("TRUNCATE");
      syntax->overflow = ListAggOverflow::Truncate;
      if (!at(")") && !at("WITH") && !at("WITHOUT")) {
        operands.push_back(value());
        syntax->indicator = true;
      }
      if (eat("WITH")) syntax->count = ListAggOverflowCount::WithCount;
      else if (eat("WITHOUT")) syntax->count = ListAggOverflowCount::WithoutCount;
      if (syntax->count != ListAggOverflowCount::Default) expect("COUNT");
    }
    syntax->overflowRange.end = previous().range.end;
  }
  expect(")");
  if (eat("WITHIN")) {
    expect("GROUP");
    expect("(");
    expect("ORDER");
    expect("BY");
    do {
      if (syntax->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail("LISTAGG ordering key limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      operands.push_back(value());
      WindowOrdering order;
      order.descending = eat("DESC");
      if (!order.descending) order.explicitAscending = eat("ASC");
      if (eat("NULLS")) {
        if (eat("FIRST")) order.nulls = "FIRST";
        else { expect("LAST"); order.nulls = "LAST"; }
      }
      syntax->ordering.push_back(std::move(order));
    } while (eat(","));
    expect(")");
  }
  Expr out{ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands)};
  out.distinct = distinct;
  out.oracleListAgg = std::move(syntax);
  return node(std::move(out));
}
Statement Parser::packageStatement() {
  fail("package syntax requires the Oracle frontend",DiagnosticCode::UnsupportedSyntax);
}
Statement OracleParser::packageStatement() { return compatiblePackageStatement(); }

Statement Parser::compatiblePackageStatement() {
  const bool edb = context_.options.extension == SqlExtension::EdbAdvancedServer;
  const auto packageType = [&] {
    auto type = typeSpec();
    if (!edb || !eat("%")) return type;
    if (eat("TYPE")) type.anchor = TypeAnchor::Type;
    else {
      expect("ROWTYPE");
      type.anchor = TypeAnchor::RowType;
    }
    type.origin.end = previous().range.end;
    return type;
  };
  Statement result;
  result.kind=StatementKind::Package;
  auto package=std::make_shared<PackageSyntax>();
  package->drop=eat("DROP");
  if(!package->drop) {
    expect("CREATE");
    if(eat("OR")) {expect("REPLACE");package->replace=true;}
    if(!edb && eat("EDITIONABLE"))package->edition=PackageEdition::Editionable;
    else if(!edb && eat("NONEDITIONABLE"))package->edition=PackageEdition::NonEditionable;
  }
  expect("PACKAGE");
  if (at("BODY") && !package->drop)
    fail("CREATE PACKAGE BODY uses the procedural compiler", DiagnosticCode::UnsupportedSyntax);
  package->bodyOnly = package->drop && eat("BODY");
  package->name = package->drop ? referencedName(NameCompletionKind::Package) : qualifiedName();
  if(package->name.size()>2)fail("package names allow only a schema qualifier");
  if(!package->drop) {
    if(eat("AUTHID")) {
      if(eat("CURRENT_USER"))package->auth=PackageAuth::CurrentUser;
      else {expect("DEFINER");package->auth=PackageAuth::Definer;}
    }
    if(!eat("AS"))expect("IS");
    while(!at("END")) {
      syntaxNode();
      using Kind=PackageDeclarationKind;
      BasicPackageDeclaration<NamePart,QualifiedName> declaration;
      declaration.origin.begin=current().range.begin;
      if (edb && eat("PRAGMA")) {
        expect("RESTRICT_REFERENCES");
        expect("(");
        BasicPackageRestriction<NamePart> pragma;
        pragma.origin.begin = declaration.origin.begin;
        if (eat("DEFAULT")) pragma.routine = {context_.ast.intern("DEFAULT"), false, previous().range};
        else pragma.routine = namePart();
        expect(",");
        do {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"RNDS", "RNPS", "TRUST", "WNDS", "WNPS"};
          const auto flag = asciiUpper(current().value);
          if (current().kind != TokenKind::Word ||
              (flag != "RNDS" && flag != "RNPS" && flag != "TRUST" && flag != "WNDS" && flag != "WNPS"))
            fail("invalid EDB RESTRICT_REFERENCES flag");
          syntaxNode();
          take();
          pragma.flags.push_back(flag);
        } while (eat(","));
        expect(")");
        expect(";");
        pragma.origin.end = previous().range.end;
        package->edbRestrictions.push_back(std::move(pragma));
        continue;
      }
      if (edb && at("CURSOR"))
        fail("EDB public static cursor declarations require procedural catalog binding", DiagnosticCode::UnsupportedSyntax);
      if (edb && eat("TYPE")) {
        declaration.name = namePart();
        expect("IS");
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"RECORD", "REF CURSOR"};
        if (eat("RECORD")) {
          declaration.kind = Kind::RecordType;
          expect("(");
          do {
            syntaxNode();
            auto &field = declaration.recordFields.emplace_back();
            field.origin.begin = current().range.begin;
            field.name = namePart();
            field.type = packageType();
            if (eat("NOT")) {
              expect("NULL");
              field.notNull = true;
            }
            if (eat("DEFAULT") || eat(":=")) {
              field.initializer = expression();
              requireScalar(field.initializer);
            }
            field.origin.end = previous().range.end;
          } while (eat(","));
          expect(")");
        } else {
          expect("REF");
          expect("CURSOR");
          declaration.kind = Kind::RefCursorType;
          if (eat("RETURN")) declaration.cursorResult = packageType();
        }
        expect(";");
        declaration.origin.end = previous().range.end;
        package->declarations.push_back(std::move(declaration));
        continue;
      }
      const bool procedure=eat("PROCEDURE");
      const bool function=!procedure && eat("FUNCTION");
      declaration.name=namePart();
      if(procedure || function) {
        declaration.kind=procedure?Kind::Procedure:Kind::Function;
        if(eat("(")) {
          do {
            syntaxNode();
            BasicPackageParameter<NamePart,QualifiedName> parameter;
            parameter.origin.begin=current().range.begin;
            parameter.name=namePart();
            if(eat("IN"))parameter.mode=eat("OUT")?ParameterMode::InOut:ParameterMode::In;
            else if(eat("OUT"))parameter.mode=ParameterMode::Out;
            parameter.noCopy=!edb && eat("NOCOPY");
            parameter.type=packageType();
            if(eat("DEFAULT") || eat(":=")) {
              parameter.defaultValue=expression();
              requireScalar(parameter.defaultValue);
            }
            parameter.origin.end=previous().range.end;
            declaration.parameters.push_back(std::move(parameter));
          } while(eat(","));
          expect(")");
        }
        if(function) {
          expect("RETURN");
          declaration.type=packageType();
          declaration.deterministic=eat("DETERMINISTIC");
          if (completionNameAhead() && !declaration.deterministic && package->auth != PackageAuth::CurrentUser &&
              featureStatus(context_.dialect, context_.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            nameCompletionProbe_->keywords.emplace_back("SQL_MACRO");
        }
        if (at("SQL_MACRO")) {
          if (!function || declaration.deterministic || package->auth == PackageAuth::CurrentUser)
            fail("SQL_MACRO requires a function in a definer-rights package without DETERMINISTIC",
                 DiagnosticCode::InvalidQueryShape);
          const auto available = [&](SqlFeature feature, const char *requirement) {
            const auto status = featureStatus(context_.dialect, context_.options, feature);
            if (status == FeatureStatus::RequiresNewerVersion) fail(requirement, DiagnosticCode::UnsupportedVersion);
            if (status == FeatureStatus::Unavailable)
              fail("SQL_MACRO is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
          };
          available(SqlFeature::OracleTableMacro, "SQL_MACRO requires Oracle 19.7 or later");
          auto &macro = declaration.oracleSqlMacro.emplace();
          macro.origin = take().range;
          if (at("(")) {
            available(SqlFeature::OracleExplicitMacroKind, "explicit SQL_MACRO kind requires Oracle 21c or later");
            take();
            if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE", "SCALAR", "TYPE =>"};
            if (eat("TYPE")) {
              expect("=>");
              if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE", "SCALAR"};
            }
            if (eat("SCALAR")) macro.kind = OracleSqlMacroKind::Scalar;
            else expect("TABLE");
            expect(")");
            macro.explicitKind = true;
            macro.origin.end = previous().range.end;
          }
        }
      } else if(eat("EXCEPTION"))declaration.kind=Kind::Exception;
      else {
        const bool constant=eat("CONSTANT");
        declaration.kind=constant?Kind::Constant:Kind::Variable;
        declaration.type=packageType();
        if(eat("DEFAULT") || eat(":=")) {
          declaration.initializer=expression();
          requireScalar(declaration.initializer);
        }
      }
      expect(";");
      declaration.origin.end=previous().range.end;
      package->declarations.push_back(std::move(declaration));
    }
    expect("END");
    if(nameToken())package->endName=namePart();
  }
  result.package=std::move(package);
  return result;
}
Parser::DdlGrammar OracleParser::ddlGrammar() const {
  DdlGrammar g;
  g.oracle = true;
  return g;
}
Parser::DmlGrammar OracleParser::dmlGrammar() const {
  DmlGrammar g;
  g.qualifiedAssignment = true;
  g.updateFrom = true;
  g.returning = true;
  g.returningInto = true;
  g.defaultValues = false;
  g.multiValues = false;
  g.leadingWith = false;
  return g;
}
bool OracleParser::nameToken() const {
  if (context_.names.oraclePlSql && context_.options.extension == SqlExtension::None &&
      (at("STORED") || at("ROWS"))) return true;
  return at("VALUE") || at("KEY") || (!at("LEVEL") && !at("PRIOR") && Parser::nameToken());
}
bool OracleParser::dialectRowSourceAhead() const {
  if (at("TABLE") && at("(", 1)) return true;
  if (!nameToken()) return false;
  std::size_t last = 0;
  while (last < 4 && at(".", last + 1)) last += 2;
  return at("(", last + 1);
}
TableSource OracleParser::dialectRowSource() {
  const auto begin = current().range.begin;
  TableSource source;
  auto &row = source.oracleRowSource.emplace();
  if (eat("TABLE")) {
    row.form = OracleRowSource::Form::Collection;
    expect("(");
    if (queryAhead()) {
      const auto queryStart = current().range.begin;
      const auto query = nestedQuery();
      Expr subquery{ExprKind::Subquery, {queryStart, previous().range.end}, {}, {}, {}};
      subquery.query = query;
      row.value = node(std::move(subquery));
    } else {
      row.value = expression();
      requireScalar(row.value);
    }
    expect(")");
  } else {
    noteReferencedName(NameCompletionKind::RowFunction);
    row.value = primary();
    const auto &call = context_.ast.expression(row.value);
    if (call.kind != ExprKind::Call || call.name.empty() || call.distinct || call.withinGroup ||
        call.window || call.oracleListAgg ||
        std::any_of(call.operands.begin(), call.operands.end(), [&](const auto id) {
          return context_.ast.expression(id).kind == ExprKind::Star;
        }))
      fail("expected a table function call in Oracle FROM");
  }
  row.origin = {begin, previous().range.end};
  source.alias = alias(true);
  source.range = {begin, previous().range.end};
  return source;
}
void OracleParser::hierarchyClause(SelectStatement &s) {
  if (!at("START") && !at("CONNECT")) return;
  auto &hierarchy = s.hierarchy.emplace();
  while (at("START") || at("CONNECT")) {
    const bool start = at("START");
    auto &condition = start ? hierarchy.startWith : hierarchy.connectBy;
    auto &range = start ? hierarchy.startWithRange : hierarchy.connectByRange;
    if (condition && start) fail("duplicate START WITH clause");
    if (condition)
      fail("multiple CONNECT BY clauses are outside the documented Oracle hierarchy grammar",
           DiagnosticCode::UnsupportedSyntax);
    const auto clause = take();
    expect(start ? "WITH" : "BY");
    if (!start) hierarchy.noCycle = eat("NOCYCLE");
    condition = expression();
    requireScalar(condition);
    range = {clause.range.begin, previous().range.end};
  }
  if (at("WHERE")) fail("Oracle WHERE must precede START WITH and CONNECT BY");
}
ExprId OracleParser::paginationExpression() {
  if (at("ROW") || at("ROWS") || at("ONLY") || at("WITH") || at("PERCENT") || at("OFFSET") || at("FETCH"))
    fail("expected an Oracle row-count/offset expression");
  struct CompletionScope {
    bool &active;
    bool previous;
    ~CompletionScope() { active = previous; }
  } scope{oraclePaginationExpression_, oraclePaginationExpression_};
  oraclePaginationExpression_ = nameCompletionProbe_ != nullptr;
  const auto root = expression(51);
  requireScalar(root);
  return root;
}
void OracleParser::pagination(SelectStatement &s) {
  if ((at("OFFSET") || at("FETCH")) && !context_.options.oracleAtLeast(12))
    fail("Oracle OFFSET and FETCH require Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
  const auto complete = [&](std::initializer_list<const char *> alternatives, bool value = false) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.oraclePagination = true;
    site.oraclePaginationValue = value;
    site.keywordPunctuation = true;
    site.keywords.assign(alternatives.begin(), alternatives.end());
  };
  if (eat("OFFSET")) {
    complete({"NULL"}, true);
    s.limit.offset = paginationExpression();
    complete({"ROWS", "ROW"});
    if (!eat("ROW")) expect("ROWS");
    s.limit.syntax = LimitSyntax::Fetch;
    complete({"FETCH FIRST", "FETCH NEXT"});
  }
  if (eat("FETCH")) {
    complete({"FIRST", "NEXT"});
    if (!eat("FIRST")) expect("NEXT");
    complete({"ROWS", "ROW", "NULL"}, true);
    if (at("ROW") || at("ROWS")) {
      s.limit.count = node({ExprKind::Number, current().range, "1", {}, {}});
    } else {
      s.limit.count = paginationExpression();
      complete({"ROWS", "ROW", "PERCENT"});
      if (eat("PERCENT")) {
        s.limit.unit = RowLimitUnit::Percent;
        complete({"ROWS", "ROW"});
      }
    }
    if (!eat("ROW")) expect("ROWS");
    complete({"ONLY", "WITH TIES"});
    if (eat("WITH")) {
      complete({"TIES"});
      expect("TIES");
      s.limit.withTies = true;
    } else {
      expect("ONLY");
    }
    s.limit.syntax = LimitSyntax::Fetch;
  }
  if (at("OFFSET") || at("FETCH")) fail("Oracle row limiting requires OFFSET before a single FETCH clause");
}
void OracleParser::lockingRead(SelectStatement &s) {
  if (!at("FOR")) return;
  syntaxNode();
  RowLockSyntax lock;
  lock.origin.begin = take().range.begin;
  expect("UPDATE");
  if (eat("OF")) {
    do {
      syntaxNode();
      lock.targets.push_back(qualifiedName());
    } while (eat(","));
  }
  if (eat("NOWAIT")) lock.wait = RowLockWait::NoWait;
  else if (eat("SKIP")) {
    expect("LOCKED");
    lock.wait = RowLockWait::SkipLocked;
  } else if (eat("WAIT")) {
    const auto requireExtendedWait = [&] {
      const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExtendedRowLockWait);
      if (status != FeatureStatus::Available)
        fail("WAIT FOREVER and explicit WAIT units require Oracle 26ai",
             status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                           : DiagnosticCode::UnsupportedSyntax);
    };
    if (at("FOREVER")) {
      requireExtendedWait();
      take();
      lock.wait = RowLockWait::Forever;
    } else {
      auto interval = std::to_string(ddlUnsignedInteger());
      if (at("SECONDS") || at("MILLISECONDS") || at("MICROSECONDS")) {
        requireExtendedWait();
        const auto unit = at("SECONDS") ? RowLockWaitUnit::Seconds :
            at("MILLISECONDS") ? RowLockWaitUnit::Milliseconds : RowLockWaitUnit::Microseconds;
        take();
        lock.explicitWait = RowLockDuration{std::move(interval), unit};
      } else {
        lock.waitSeconds = std::move(interval);
      }
    }
  }
  if (at("FOR") || at("NOWAIT") || at("WAIT") || at("SKIP"))
    fail("Oracle permits a single FOR UPDATE clause with a single wait option");
  lock.origin.end = previous().range.end;
  s.rowLocks.push_back(std::move(lock));
}
std::pair<std::string, int> OracleParser::binaryOperator() const {
  if (at("||"))
    return {"CONCAT", 80};
  return Parser::binaryOperator();
}
} // namespace navidog::sql::compiler
