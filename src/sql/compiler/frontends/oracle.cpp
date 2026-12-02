#include "frontends.hpp"
namespace navidog::sql::compiler {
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
Statement OracleParser::packageStatement() {
  Statement result;
  result.kind=StatementKind::Package;
  auto package=std::make_shared<PackageSyntax>();
  package->drop=eat("DROP");
  if(!package->drop) {
    expect("CREATE");
    if(eat("OR")) {expect("REPLACE");package->replace=true;}
    if(eat("EDITIONABLE"))package->edition=PackageEdition::Editionable;
    else if(eat("NONEDITIONABLE"))package->edition=PackageEdition::NonEditionable;
  }
  expect("PACKAGE");
  if (at("BODY") && !package->drop)
    fail("CREATE PACKAGE BODY uses the procedural compiler", DiagnosticCode::UnsupportedSyntax);
  package->bodyOnly = package->drop && eat("BODY");
  package->name = package->drop ? referencedName(NameCompletionKind::Package) : qualifiedName();
  if(package->name.size()>2)fail("Oracle package names allow only a schema qualifier");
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
            parameter.noCopy=eat("NOCOPY");
            parameter.type=typeSpec();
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
          declaration.type=typeSpec();
          declaration.deterministic=eat("DETERMINISTIC");
        }
      } else if(eat("EXCEPTION"))declaration.kind=Kind::Exception;
      else {
        const bool constant=eat("CONSTANT");
        declaration.kind=constant?Kind::Constant:Kind::Variable;
        declaration.type=typeSpec();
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
  g.returning = true;
  g.returningInto = true;
  g.defaultValues = false;
  g.multiValues = false;
  g.leadingWith = false;
  return g;
}
bool OracleParser::nameToken() const {
  return at("VALUE") || (!at("LEVEL") && !at("PRIOR") && Parser::nameToken());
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
ExprId OracleParser::paginationLiteralExpression() {
  // Oracle 19c permits numeric expressions, NULL and signed/fractional values.
  // Keep this first extension independent of unresolved column/function scope.
  if (at("ROW") || at("ROWS") || at("ONLY") || at("WITH") || at("PERCENT") || at("OFFSET") || at("FETCH"))
    fail("expected an Oracle row-count/offset expression");
  const auto root=expression(51);
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(context_);
    const auto &value=context_.ast.expression(work.back());
    work.pop_back();
    const bool scalar=value.kind==ExprKind::Number || value.kind==ExprKind::Null || value.kind==ExprKind::Parameter;
    const bool sign=value.kind==ExprKind::Unary && (value.value=="+" || value.value=="-");
    const bool arithmetic=value.kind==ExprKind::Binary &&
        (value.value=="+" || value.value=="-" || value.value=="*" || value.value=="/");
    if (!scalar && !sign && !arithmetic)
      fail("Oracle pagination currently covers numeric literals/arithmetic, NULL and bind parameters; other expression scope requires further validation",
           DiagnosticCode::UnsupportedSyntax);
    work.insert(work.end(),value.operands.begin(),value.operands.end());
  }
  return root;
}
void OracleParser::pagination(SelectStatement &s) {
  if (eat("OFFSET")) {
    s.limit.offset=paginationLiteralExpression();
    if (!eat("ROW")) expect("ROWS");
    s.limit.syntax=LimitSyntax::Fetch;
  }
  if (eat("FETCH")) {
    if (!eat("FIRST")) expect("NEXT");
    s.limit.count=(at("ROW") || at("ROWS"))?
        node({ExprKind::Number,current().range,"1",{}, {}}):paginationLiteralExpression();
    if (at("PERCENT"))
      fail("Oracle percentage pagination requires a separate percentage/row-count model",DiagnosticCode::UnsupportedSyntax);
    if (!eat("ROW")) expect("ROWS");
    if (eat("WITH")) {expect("TIES");s.limit.withTies=true;}
    else expect("ONLY");
    s.limit.syntax=LimitSyntax::Fetch;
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
    if (at("FOREVER"))
      fail("WAIT FOREVER is outside the Oracle 19c locking syntax baseline", DiagnosticCode::UnsupportedSyntax);
    lock.waitSeconds = std::to_string(ddlUnsignedInteger());
    if (at("SECONDS") || at("MILLISECONDS") || at("MICROSECONDS"))
      fail("explicit WAIT units are outside the Oracle 19c locking syntax baseline", DiagnosticCode::UnsupportedSyntax);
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
