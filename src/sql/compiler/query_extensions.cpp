#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"
#include <charconv>
#include <utility>

namespace navidog::sql::compiler {
namespace {
bool unitFraction(std::string_view text, bool negative) {
  if (text.empty() || text.size() > 512) return false;
  int exponent = 0;
  if (const auto at = text.find_first_of("eE"); at != std::string_view::npos) {
    auto suffix = text.substr(at + 1);
    if (!suffix.empty() && suffix.front() == '+') suffix.remove_prefix(1);
    const auto *end = suffix.data() + suffix.size();
    const auto parsed = std::from_chars(suffix.data(), end, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != end || exponent < -1000 || exponent > 1000) return false;
    text = text.substr(0, at);
  }
  std::string digits(text);
  auto point = digits.find('.');
  if (point == std::string::npos) point = digits.size();
  else digits.erase(point, 1);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return false;
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return true;
  if (negative) return false;
  const int integralDigits = int(point) + exponent - int(first);
  return integralDigits <= 0 || (integralDigits == 1 && digits[first] == '1' &&
                                digits.find_first_not_of('0', first + 1) == std::string::npos);
}
}

ExprId Parser::starRocksQualify(const SelectStatement &select) {
  for (const auto &projection : select.projections) {
    const auto &item = context_.ast.expression(projection.expression);
    if (item.kind != ExprKind::Name) {
      context_.report(DiagnosticCode::ExpectedToken, item.range,
                      "StarRocks QUALIFY requires named columns in the SELECT list");
      throw ParseFailure{};
    }
  }

  // The server treats the last comparison as part of the clause, even
  // when the left operand has a lower-precedence operator of its own.
  const auto tail = [&](std::size_t index) {
    if (index >= tokens_.size() || tokens_[index].kind == TokenKind::End) return true;
    const auto ahead = index - cursor_;
    return at(";", ahead) || at(")", ahead) || at("ORDER", ahead) ||
           at("LIMIT", ahead) || at("UNION", ahead) || at("INTERSECT", ahead) ||
           at("EXCEPT", ahead) || at("INTO", ahead);
  };
  std::optional<std::size_t> comparison;
  std::size_t nesting = 0;
  for (auto i = cursor_; i < tokens_.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (!nesting && tail(i)) break;
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(" || token.value == "[") {
      ++nesting;
    } else if (token.value == ")" || token.value == "]") {
      if (!nesting) break;
      --nesting;
    } else if (!nesting &&
               (token.value == "=" || token.value == "!=" || token.value == "<>" ||
                token.value == "<" || token.value == ">" || token.value == "<=" ||
                token.value == ">=" || token.value == "<=>")) {
      if (i + 1 < tokens_.size() && tokens_[i + 1].kind == TokenKind::Number && tail(i + 2)) {
        comparison = i;
        break;
      }
    }
  }
  if (!comparison)
    fail("StarRocks QUALIFY must end with a comparison to an unsigned integer literal");
  const auto begin = current().range.begin;
  const auto left = [&] {
    struct RestoreComparison {
      std::optional<std::size_t> &slot, saved;
      ~RestoreComparison() { slot = saved; }
    } restore{qualifyComparison_, qualifyComparison_};
    qualifyComparison_ = comparison;
    return expression();
  }();
  requireScalar(left);
  if (cursor_ < *comparison) (void)alias(false);
  if (cursor_ != *comparison)
    fail("expected a comparison operator in StarRocks QUALIFY");
  const auto op = binaryOperator().first;
  take();
  const auto &literal = current();
  std::int64_t value = 0;
  const auto end = literal.value.data() + literal.value.size();
  const auto parsed = std::from_chars(literal.value.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value < 0)
    fail("StarRocks QUALIFY requires an integer literal between 0 and 9223372036854775807");
  const auto right = primary();
  return node({ExprKind::Binary, {begin, previous().range.end}, op, {}, {left, right}});
}

std::string unpivotDefaultLabel(const std::vector<std::string> &columns) {
  std::string label;
  for (std::size_t i=0;i<columns.size();++i) {
    if (i) label+='_';
    label+=columns[i];
  }
  return label;
}
bool Parser::pivotAhead() const {
  const bool calcite=context_.dialect==Dialect::PostgreSQL && context_.options.calciteExtensions;
  return (calcite || context_.dialect == Dialect::Oracle || context_.dialect == Dialect::SQLServer) &&
      at("PIVOT") && (at("(", 1) || at("XML", 1));
}
void Parser::pivotClause(TableSource &table) {
  if (!pivotAhead()) return;
  const bool oracle = context_.dialect == Dialect::Oracle;
  const bool calcite = context_.dialect == Dialect::PostgreSQL;
  auto pivot = std::make_shared<PivotSyntax>();
  pivot->origin.begin = take().range.begin;
  if (at("XML")) fail("PIVOT XML requires dynamic XML result types", DiagnosticCode::UnsupportedSyntax);
  expect("(");
  if (current().kind != TokenKind::Word)
    fail("expected a native aggregate in PIVOT");
  const auto name = asciiUpper(current().value);
  if (name != "SUM" && name != "AVG" && name != "MIN" && name != "MAX" && name != "COUNT" &&
      !(name == "COUNT_BIG" && !oracle && !calcite))
    fail("PIVOT aggregate is outside the supported native subset", DiagnosticCode::UnsupportedSyntax);
  pivot->aggregate = asciiUpper(take().value);
  expect("(");
  pivot->argumentOrigin.begin = current().range.begin;
  if ((oracle || calcite) && name == "COUNT" && eat("*")) {
    // An empty argument represents COUNT(*).
  } else pivot->argument = qualifiedName();
  pivot->argumentOrigin.end = previous().range.end;
  expect(")");
  if ((oracle || calcite) && (eat("AS") || (nameToken() && !at("FOR"))))
    pivot->aggregateAlias = namePart();
  expect("FOR");
  pivot->axisOrigin.begin = current().range.begin;
  const bool parenthesized=calcite && eat("(");
  do {
    if (pivot->axes.size()>=context_.options.limits.columnsPerQuery)
      fail("PIVOT axis width limit exceeded",DiagnosticCode::ResourceLimit);
    syntaxNode();
    pivot->axes.push_back(namePart());
  } while (parenthesized && eat(","));
  if (parenthesized) expect(")");
  pivot->axisOrigin.end = previous().range.end;
  expect("IN");
  expect("(");
  do {
    if (pivot->buckets.size() >= context_.options.limits.columnsPerQuery)
      fail("PIVOT output column limit exceeded", DiagnosticCode::ResourceLimit);
    BasicPivotBucket<NamePart> bucket;
    bucket.origin.begin = current().range.begin;
    if (oracle || calcite) {
      const bool tuple=calcite && eat("(");
      do {
        if (bucket.values.size()>=context_.options.limits.columnsPerQuery)
          fail("PIVOT bucket width limit exceeded",DiagnosticCode::ResourceLimit);
        const auto id=expression();
        const auto &value=context_.ast.expression(id);
        const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
            (value.value=="+" || value.value=="-") &&
            context_.ast.expression(value.operands.front()).kind==ExprKind::Number;
        if (!signedNumber && value.kind!=ExprKind::Number && value.kind!=ExprKind::String &&
            value.kind!=ExprKind::Null)
          fail("PIVOT requires static scalar IN values in this subset",DiagnosticCode::UnsupportedSyntax);
        bucket.values.push_back(id);
      } while (tuple && eat(","));
      if (tuple) expect(")");
      if (eat("AS") || nameToken()) bucket.name = namePart();
    } else bucket.name = namePart();
    bucket.origin.end = previous().range.end;
    pivot->buckets.push_back(std::move(bucket));
  } while (eat(","));
  expect(")");
  expect(")");
  pivot->origin.end = previous().range.end;
  if (oracle && table.alias)
    fail("Oracle PIVOT accepts the relation alias after the clause");
  pivot->inputAlias = table.alias;
  pivot->relationAlias = alias(true);
  if (!oracle && !pivot->relationAlias)
    fail("PIVOT needs an output relation alias");
  table.pivot = std::move(pivot);
}
bool Parser::unpivotAhead() const {
  const bool oracle=context_.dialect==Dialect::Oracle;
  const bool calcite=context_.dialect==Dialect::PostgreSQL && context_.options.calciteExtensions;
  if (!oracle && !calcite && context_.dialect!=Dialect::SQLServer) return false;
  return at("UNPIVOT") && (at("(",1) || ((oracle || calcite) && (at("INCLUDE",1) || at("EXCLUDE",1))));
}
void Parser::unpivotClause(TableSource &table) {
  if (!unpivotAhead()) return;
  if (table.pivot || table.rowMatch)
    fail("chaining UNPIVOT with another table transform requires a subquery",DiagnosticCode::UnsupportedSyntax);
  const bool oracle=context_.dialect==Dialect::Oracle;
  const bool calcite=context_.dialect==Dialect::PostgreSQL;
  auto unpivot=std::make_shared<UnpivotSyntax>();
  unpivot->origin.begin=take().range.begin;
  if ((oracle || calcite) && (at("INCLUDE") || at("EXCLUDE"))) {
    unpivot->includeNulls=eat("INCLUDE");
    if (!*unpivot->includeNulls) expect("EXCLUDE");
    expect("NULLS");
  }
  const auto columns=[&] {
    std::vector<NamePart> result;
    const bool tuple=(oracle || calcite) && eat("(");
    do {
      if (result.size()>=context_.options.limits.columnsPerQuery)
        fail("UNPIVOT tuple width limit exceeded",DiagnosticCode::ResourceLimit);
      syntaxNode();
      result.push_back(namePart());
    } while (tuple && eat(","));
    if (tuple) expect(")");
    return result;
  };
  expect("(");
  unpivot->measures=columns();
  expect("FOR");
  unpivot->descriptors=columns();
  expect("IN");
  expect("(");
  do {
    if (unpivot->inputs.size()>=context_.options.limits.columnsPerQuery)
      fail("UNPIVOT input column limit exceeded",DiagnosticCode::ResourceLimit);
    syntaxNode();
    UnpivotSyntax::Input input;
    input.origin.begin=current().range.begin;
    input.columns=columns();
    if ((oracle || calcite) && eat("AS")) {
      const bool tuple=eat("(");
      do {
        if (input.labels.size()>=context_.options.limits.columnsPerQuery)
          fail("UNPIVOT label width limit exceeded",DiagnosticCode::ResourceLimit);
        const auto id=expression();
        const auto &value=context_.ast.expression(id);
        if (calcite && value.kind!=ExprKind::String && value.kind!=ExprKind::Null)
          fail("Calcite UNPIVOT currently requires text or NULL labels",DiagnosticCode::UnsupportedSyntax);
        const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
            (value.value=="-" || value.value=="+") &&
            context_.ast.expression(value.operands.front()).kind==ExprKind::Number;
        if (!signedNumber && value.kind!=ExprKind::Number && value.kind!=ExprKind::String &&
            value.kind!=ExprKind::Null && value.kind!=ExprKind::TypedLiteral && value.kind!=ExprKind::Interval)
          fail("UNPIVOT labels require static literals",DiagnosticCode::UnsupportedSyntax);
        input.labels.push_back(id);
      } while (tuple && eat(","));
      if (tuple) expect(")");
    }
    input.origin.end=previous().range.end;
    unpivot->inputs.push_back(std::move(input));
  } while (eat(","));
  expect(")");
  expect(")");
  unpivot->origin.end=previous().range.end;
  if (oracle && table.alias)
    fail("Oracle UNPIVOT accepts the relation alias after the clause");
  unpivot->inputAlias=table.alias;
  unpivot->relationAlias=alias(true);
  if (!oracle && !unpivot->relationAlias)
    fail("UNPIVOT needs an output relation alias in this dialect");
  table.unpivot=std::move(unpivot);
}
std::string_view windowNullTreatmentName(WindowNullTreatment mode) {
  switch (mode) {
  case WindowNullTreatment::Respect: return "RESPECT NULLS";
  case WindowNullTreatment::Ignore: return "IGNORE NULLS";
  }
  return {};
}

std::string_view windowValuePositionName(WindowValuePosition position) {
  switch (position) {
  case WindowValuePosition::First: return "FROM FIRST";
  case WindowValuePosition::Last: return "FROM LAST";
  }
  return {};
}
const char *windowExclusionName(WindowExclusion exclusion) {
  switch(exclusion) {
  case WindowExclusion::None:return "";
  case WindowExclusion::NoOthers:return "NO OTHERS";
  case WindowExclusion::CurrentRow:return "CURRENT ROW";
  case WindowExclusion::Group:return "GROUP";
  case WindowExclusion::Ties:return "TIES";
  }
  return "INVALID";
}
QueryId Parser::nestedQuery() {
  if (!queryAhead())
    fail("expected a query expression", DiagnosticCode::UnsupportedSyntax);
  struct CompletionScope {
    bool &active;
    bool previous;
    ~CompletionScope() { active = previous; }
  } scope{oraclePaginationExpression_, oraclePaginationExpression_};
  oraclePaginationExpression_ = false;
  auto query = select(true);
  return storeQuery(std::move(query));
}

bool Parser::namedWindowsAllowed() const {
  return context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::H2 ||
         context_.dialect == Dialect::SQLite || context_.dialect == Dialect::Firebird ||
         context_.dialect == Dialect::Kylin || context_.options.extension == SqlExtension::BigQuery ||
         (context_.dialect == Dialect::Trino && context_.options.extension != SqlExtension::PrestoSql) ||
         dmlGrammar().mysql ||
         featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
}
void Parser::requireNamedWindows() const {
  if (namedWindowsAllowed()) return;
  if (context_.dialect == Dialect::SQLServer)
    fail("named windows require SQL Server 2022 or later and database compatibility level 160 or higher",
         DiagnosticCode::UnsupportedVersion);
  if (context_.options.extension == SqlExtension::PrestoSql)
    fail("PrestoSQL 350 requires an inline OVER specification", DiagnosticCode::UnsupportedVersion);
  fail("named windows are unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
}
std::string Parser::windowName(const NamePart &part) const {
  auto value = canonicalIdentifier(
      context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
  const bool sqlServerIgnoreCase = context_.dialect == Dialect::SQLServer &&
      !context_.options.sqlServerCaseSensitiveIdentifiers.value_or(
          context_.names.fabricWarehouseCaseSensitive.value_or(false));
  if (dmlGrammar().mysql || context_.dialect == Dialect::SQLite || sqlServerIgnoreCase ||
      context_.options.extension == SqlExtension::BigQuery)
    for (auto &c : value)
      if (c >= 'A' && c <= 'Z')
        c += 32;
  return value;
}
Parser::PendingWindow Parser::windowBody() {
  expect("(");
  PendingWindow result;
  auto &spec = result.spec;
  auto &operands = result.keys;
  if ((namedWindowsAllowed() || context_.dialect == Dialect::SQLServer) &&
      nameToken() && !at("PARTITION") && !at("RANGE") && !at("GROUPS") && !at("ROWS") && !at("EXCLUDE")) {
    requireNamedWindows();
    result.parent = namePart();
  }
  if (eat("PARTITION")) {
    expect("BY");
    do {
      operands.push_back(expression());
      ++spec.partitions;
    } while (eat(","));
  }
  if (eat("ORDER")) {
    expect("BY");
    do {
      operands.push_back(expression());
      WindowOrdering order;
      if (eat("DESC"))
        order.descending = true;
      else
        order.explicitAscending = eat("ASC");
      if (eat("NULLS")) {
        if (!nullOrdering())
          fail("NULLS FIRST/LAST is not supported by this dialect");
        if (eat("FIRST"))
          order.nulls = "FIRST";
        else {
          expect("LAST");
          order.nulls = "LAST";
        }
      }
      spec.ordering.push_back(std::move(order));
    } while (eat(","));
  }
  if (at("ROWS") || at("RANGE") || at("GROUPS")) {
    spec.frameUnit = asciiUpper(take().value);
    if (spec.frameUnit == "GROUPS" &&
        (dmlGrammar().mysql || ddlGrammar().sqlserver || ddlGrammar().oracle))
      fail("GROUPS window frames are not supported in this dialect baseline");
    spec.between = eat("BETWEEN");
    auto bound = [&] {
      if (eat("UNBOUNDED")) {
        if (eat("PRECEDING"))
          return WindowBound::UnboundedPreceding;
        expect("FOLLOWING");
        return WindowBound::UnboundedFollowing;
      }
      if (eat("CURRENT")) {
        expect("ROW");
        return WindowBound::CurrentRow;
      }
      if (ddlGrammar().sqlserver && spec.frameUnit=="RANGE")
        fail("SQL Server RANGE does not allow numeric offsets");
      operands.push_back(expression(61));
      if (eat("PRECEDING"))
        return WindowBound::Preceding;
      expect("FOLLOWING");
      return WindowBound::Following;
    };
    spec.start = bound();
    if (spec.between) {
      expect("AND");
      spec.end = bound();
    }
    if (spec.start == WindowBound::UnboundedFollowing ||
        spec.end == WindowBound::UnboundedPreceding ||
        (!spec.between && spec.start == WindowBound::Following) ||
        (spec.between &&
         static_cast<int>(spec.start) > static_cast<int>(spec.end)))
      fail("invalid window frame bound order");
  }
  if (eat("EXCLUDE")) {
    if(context_.dialect!=Dialect::PostgreSQL && context_.dialect!=Dialect::SQLite)
      fail("EXCLUDE window frames are unavailable in this dialect baseline",DiagnosticCode::UnsupportedSyntax);
    if(spec.frameUnit.empty())fail("EXCLUDE requires an explicit window frame");
    if(eat("NO")){expect("OTHERS");spec.exclusion=WindowExclusion::NoOthers;}
    else if(eat("CURRENT")){expect("ROW");spec.exclusion=WindowExclusion::CurrentRow;}
    else if(eat("GROUP"))spec.exclusion=WindowExclusion::Group;
    else if(eat("TIES"))spec.exclusion=WindowExclusion::Ties;
    else fail("expected NO OTHERS, CURRENT ROW, GROUP or TIES after EXCLUDE");
  }
  expect(")");
  if(context_.dialect==Dialect::PostgreSQL)
    result.source=WindowSource{result.parent?windowName(*result.parent):std::string{},false,result.spec,result.keys.size()};
  return result;
}
bool Parser::deferWindowError(DiagnosticCode code,SourceRange range,std::string message) {
  if(context_.dialect!=Dialect::PostgreSQL) return false;
  if(analysisDiagnostics_.size()<std::max<std::size_t>(1,context_.options.limits.diagnostics))
    analysisDiagnostics_.push_back({code,range,std::move(message)});
  return true;
}
Parser::PendingWindow Parser::inheritWindow(PendingWindow child,
                                            const PendingWindow &parent) {
  const auto location=child.parent?child.parent->range:previous().range;
  if (context_.dialect == Dialect::SQLServer) {
    const char *conflict = child.spec.partitions && parent.spec.partitions ? "PARTITION BY" :
        !child.spec.ordering.empty() && !parent.spec.ordering.empty() ? "ORDER BY" :
        !child.spec.frameUnit.empty() && !parent.spec.frameUnit.empty() ? "frame" : nullptr;
    if (conflict) {
      context_.report(DiagnosticCode::InvalidQueryShape, location,
                      std::string("a named window cannot redefine ") + conflict);
      throw ParseFailure{};
    }
    const auto &partition = child.spec.partitions ? child : parent;
    const auto &order = child.spec.ordering.empty() ? parent : child;
    const auto &frame = child.spec.frameUnit.empty() ? parent : child;
    PendingWindow out;
    out.spec = frame.spec;
    out.spec.partitions = partition.spec.partitions;
    out.spec.ordering = order.spec.ordering;
    out.keys.insert(out.keys.end(), partition.keys.begin(), partition.keys.begin() + out.spec.partitions);
    const auto orderStart = order.keys.begin() + order.spec.partitions;
    out.keys.insert(out.keys.end(), orderStart, orderStart + out.spec.ordering.size());
    const auto frameStart = frame.keys.begin() + frame.spec.partitions + frame.spec.ordering.size();
    out.keys.insert(out.keys.end(), frameStart, frame.keys.end());
    return out;
  }
  if (child.spec.partitions) {
    if(deferWindowError(DiagnosticCode::InvalidQueryShape,location,"a copied window cannot override PARTITION BY")) return parent;
    fail("a copied window cannot override PARTITION BY",
         DiagnosticCode::InvalidQueryShape);
  }
  if (!parent.spec.frameUnit.empty() && deferWindowError(DiagnosticCode::InvalidQueryShape,location,
        "a window with a frame cannot be copied; reference it directly with OVER name")) {
    // Retain a bounded recovery shape so the parser can finish recognizing
    // the statement. Compilation stops before lowering this invalid expansion.
    return parent;
  }
  if (!parent.spec.frameUnit.empty())
    fail("a window with a frame cannot be copied; reference it directly with "
         "OVER name",
         DiagnosticCode::InvalidQueryShape);
  if (!child.spec.ordering.empty() && !parent.spec.ordering.empty()) {
    if(deferWindowError(DiagnosticCode::InvalidQueryShape,location,"a copied window cannot override ORDER BY")) return parent;
    fail("a copied window cannot override ORDER BY",
         DiagnosticCode::InvalidQueryShape);
  }
  PendingWindow out = parent;
  out.parent.reset();
  if (!child.spec.ordering.empty())
    out.spec.ordering = child.spec.ordering;
  out.spec.frameUnit = child.spec.frameUnit;
  out.spec.between = child.spec.between;
  out.spec.start = child.spec.start;
  out.spec.end = child.spec.end;
  out.spec.exclusion = child.spec.exclusion;
  out.keys.insert(out.keys.end(), child.keys.begin(), child.keys.end());
  return out;
}
void Parser::rowMatchClause(TableSource &source) {
  if (context_.dialect!=Dialect::Oracle || !eat("MATCH_RECOGNIZE")) return;
  if (source.alias || source.name.empty())
    fail("MATCH_RECOGNIZE requires a direct named input in this subset",DiagnosticCode::UnsupportedSyntax);
  const auto start=previous().range.begin;
  RowMatchSyntax match;
  expect("(");
  if (eat("PARTITION")) {
    expect("BY");
    match.partition=namePart();
  }
  expect("ORDER");
  expect("BY");
  match.order=namePart();
  match.descending=eat("DESC");
  if (!match.descending) eat("ASC");
  if (eat("NULLS")) {
    if (eat("FIRST")) match.nullOrdering="FIRST";
    else { expect("LAST"); match.nullOrdering="LAST"; }
  }
  expect("MEASURES");
  expect("COUNT");
  expect("(");
  expect("*");
  expect(")");
  expect("AS");
  match.measure=namePart();
  if (eat("ONE")) {
    expect("ROW");
    expect("PER");
    expect("MATCH");
  }
  if (eat("AFTER")) {
    expect("MATCH");
    expect("SKIP");
    expect("PAST");
    expect("LAST");
    expect("ROW");
  }
  expect("PATTERN");
  expect("(");
  match.variable=namePart();
  expect("+");
  expect(")");
  expect("DEFINE");
  const auto definition=namePart();
  expect("AS");
  const auto reference=namePart();
  if (windowName(definition)!=windowName(match.variable) ||
      windowName(reference)!=windowName(match.variable))
    fail("DEFINE must bind the variable declared by the single row pattern");
  expect(".");
  match.testColumn=namePart();
  if (!at("=") && !at("<>") && !at("<") && !at(">") && !at("<=") && !at(">="))
    fail("row pattern DEFINE requires a direct numeric comparison");
  match.comparison=take().value;
  const bool negative=eat("-");
  if (!negative) eat("+");
  if (current().kind!=TokenKind::Number || current().value.size()>18 ||
      current().value.find_first_not_of("0123456789")!=std::string::npos)
    fail("row pattern comparison requires a bounded integer literal");
  const auto magnitude=std::stoll(take().value);
  match.threshold=negative?-magnitude:magnitude;
  expect(")");
  match.origin={start,previous().range.end};
  source.rowMatch=std::move(match);
  source.alias=alias(true);
}
bool Parser::windowProbeHere(std::size_t ahead) const {
  return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
         tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
}
void Parser::noteWindowModifiers(std::initializer_list<const char *> keywords) {
  if (!windowProbeHere()) return;
  nameCompletionProbe_->windowModifiers = true;
  nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
}
bool Parser::windowNullTreatmentAhead() const {
  return (at("IGNORE") || at("RESPECT")) && (at("NULLS", 1) || windowProbeHere(1));
}
WindowNullTreatmentSyntax Parser::readWindowNullTreatment() {
  const auto mode = at("IGNORE") ? WindowNullTreatment::Ignore : WindowNullTreatment::Respect;
  if (mode == WindowNullTreatment::Ignore && !windowSupportsIgnoringNulls(context_.dialect))
    fail("this dialect does not support IGNORE NULLS", DiagnosticCode::UnsupportedSyntax);
  const auto start = take().range.begin;
  noteWindowModifiers({"NULLS"});
  expect("NULLS");
  return {mode, {start, previous().range.end}};
}
std::pair<std::optional<WindowNullTreatmentSyntax>, std::optional<WindowValuePositionSyntax>>
Parser::windowCallModifiers(ExprId base) {
  auto &call = context_.ast.mutableExpression(base);
  if (oracleWindowValueArgument_ && !call.windowNullTreatment && windowNullTreatmentAhead() && !at("OVER", 2))
    return {}; // The containing Oracle FIRST_VALUE/LAST_VALUE argument owns this suffix.
  auto mode = std::exchange(call.windowNullTreatment, {});
  std::optional<WindowValuePositionSyntax> position;
  const bool from = at("FROM") && (at("FIRST", 1) || at("LAST", 1) || windowProbeHere(1));
  if (!mode && !from && !windowProbeHere() && !windowNullTreatmentAhead()) return {};
  const auto dialect = context_.dialect;
  const auto status = featureStatus(dialect, context_.options, SqlFeature::WindowNullTreatment);
  std::optional<OperatorInfo> function;
  if (status != FeatureStatus::Unavailable && call.kind == ExprKind::Call &&
      !call.distinct && !call.withinGroup && !call.aggregateInputOrder) {
    std::vector<std::string> name;
    std::vector<bool> quoted;
    for (const auto &part : call.name) {
      name.push_back(canonicalIdentifier(dialect, context_.ast.identifier(part.identifier), part.quoted));
      quoted.push_back(part.quoted);
    }
    function = builtinOperator(dialect, name, quoted, call.operands.size());
  }
  const bool knownFunction = function && function->kind == RoutineKind::Window &&
                             windowSupportsNullTreatment(dialect, function->name);
  const auto positionStatus = featureStatus(dialect, context_.options, SqlFeature::WindowValuePosition);
  const bool positioned = knownFunction && function->name == "NTH_VALUE" &&
                          positionStatus != FeatureStatus::Unavailable;
  const auto noteOptions = [&] {
    if (!windowProbeHere() || status != FeatureStatus::Available || !knownFunction) return;
    auto &probe = *nameCompletionProbe_;
    probe.windowModifiers = true;
    probe.keywords = {"OVER"};
    if (!mode) {
      probe.keywords.push_back("RESPECT NULLS");
      if (windowSupportsIgnoringNulls(dialect)) probe.keywords.push_back("IGNORE NULLS");
    }
    if (positioned && !position && !mode) {
      probe.keywords.push_back("FROM FIRST");
      if (windowSupportsLastPosition(dialect)) probe.keywords.push_back("FROM LAST");
    }
  };
  noteOptions();
  if (from && positioned && !mode) {
    if (positionStatus == FeatureStatus::RequiresNewerVersion)
      fail("NTH_VALUE position requires MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
    const auto start = take().range.begin;
    if (windowSupportsLastPosition(dialect)) noteWindowModifiers({"FIRST", "LAST"});
    else noteWindowModifiers({"FIRST"});
    if (at("LAST") && !windowSupportsLastPosition(dialect))
      fail("this dialect does not support NTH_VALUE FROM LAST", DiagnosticCode::UnsupportedSyntax);
    const auto direction = eat("LAST") ? WindowValuePosition::Last : WindowValuePosition::First;
    if (direction == WindowValuePosition::First) expect("FIRST");
    position = WindowValuePositionSyntax{direction, {start, previous().range.end}};
    noteOptions();
  }
  if (windowNullTreatmentAhead()) {
    if (mode) fail("use one window NULL treatment");
    if (status == FeatureStatus::RequiresNewerVersion) {
      const auto version = dialect == Dialect::PostgreSQL ? "PostgreSQL 19" :
                           dialect == Dialect::SQLServer ? "SQL Server 2022" : "MySQL 8.0";
      fail(std::string("window NULL treatment requires ") + version + " or later", DiagnosticCode::UnsupportedVersion);
    }
    if (status == FeatureStatus::Unavailable)
      fail("this dialect profile does not support window NULL treatment", DiagnosticCode::UnsupportedSyntax);
    if (!knownFunction)
      fail("this function does not support IGNORE/RESPECT NULLS", DiagnosticCode::InvalidQueryShape);
    mode = readWindowNullTreatment();
  }
  if (mode || position) {
    if (mode) noteWindowModifiers({"OVER"});
    if (!at("OVER")) fail("window function modifiers require an OVER clause");
  }
  return {mode, position};
}

ExprId Parser::window(ExprId base) {
  if (context_.ast.expression(base).mySqlFullText && (at("OVER") || at("FILTER") || at("WITHIN")))
    fail("MATCH AGAINST does not accept aggregate or window clauses");
  if ((context_.ast.expression(base).jsonConstructor || context_.ast.expression(base).kind==ExprKind::Convert) &&
      (at("OVER") || at("FILTER") || at("WITHIN")))
    fail("scalar JSON constructors and conversions do not accept aggregate/window clauses");
  const bool withinGroup=at("WITHIN") && at("GROUP",1);
  const auto &baseExpression = context_.ast.expression(base);
  const auto sqlServerCallName = context_.dialect == Dialect::SQLServer &&
      baseExpression.kind == ExprKind::Call && baseExpression.name.size() == 1 && !baseExpression.name.front().quoted
      ? asciiUpper(context_.ast.identifier(baseExpression.name.front().identifier)) : std::string{};
  const bool sqlServerApprox = sqlServerApproxPercentile(sqlServerCallName);
  const bool sqlServerExact = sqlServerExactPercentile(sqlServerCallName);
  const bool sqlServerPercentile = sqlServerExact || sqlServerApprox;
  if (sqlServerPercentile && featureStatus(context_.dialect, context_.options, sqlServerExact
          ? SqlFeature::SqlServerExactPercentiles : SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)
    fail(sqlServerExact ? "exact percentiles require SQL Server 2012 and compatibility level 110 or later"
                        : "approximate percentiles require SQL Server 2022 and compatibility level 110 or later",
         DiagnosticCode::UnsupportedVersion);
  if (sqlServerExact && !withinGroup)
    fail("SQL Server PERCENTILE_CONT/DISC requires WITHIN GROUP (ORDER BY ...) OVER (...)");
  if (withinGroup) {
    auto call=context_.ast.expression(base);
    const auto isName=[&](const NamePart &part,std::string_view expected) {
      return canonicalIdentifier(context_.dialect,
          std::string(context_.ast.identifier(part.identifier)),part.quoted)==expected;
    };
    if (!sqlServerPercentile && (context_.dialect!=Dialect::PostgreSQL || call.kind!=ExprKind::Call ||
        call.name.empty() || call.name.size()>2 ||
        (call.name.size()==2 && !isName(call.name.front(),"pg_catalog"))))
      fail("WITHIN GROUP requires a supported native aggregate",DiagnosticCode::UnsupportedSyntax);
    const auto &name=call.name.back();
    const bool mode=isName(name,"mode");
    if (!sqlServerPercentile && !mode && !isName(name,"percentile_disc") && !isName(name,"percentile_cont"))
      fail("unknown PostgreSQL ordered-set aggregate in this frontend",DiagnosticCode::UnsupportedSyntax);
    const bool star=call.operands.size()==1 &&
        context_.ast.expression(call.operands.front()).kind==ExprKind::Star &&
        context_.ast.expression(call.operands.front()).name.empty();
    if (call.aggregateInputOrder)
      fail("WITHIN GROUP cannot be combined with aggregate ORDER BY");
    if (call.distinct)
      fail("ordered-set aggregates do not accept DISTINCT");
    if (mode && !call.operands.empty() && !star)
      fail("MODE takes no direct arguments before WITHIN GROUP");
    if (!mode && (call.operands.size()!=1 || star))
      fail("percentile requires one direct fraction argument");
    if (sqlServerPercentile) {
      const auto &fraction = context_.ast.expression(call.operands.front());
      const bool signedLiteral = fraction.kind == ExprKind::Unary && fraction.operands.size() == 1 &&
          (fraction.value == "-" || fraction.value == "+");
      const auto &literal = signedLiteral ? context_.ast.expression(fraction.operands.front()) : fraction;
      if (literal.kind != ExprKind::Number || !unitFraction(literal.value, signedLiteral && fraction.value == "-")) {
        context_.report(DiagnosticCode::InvalidQueryShape, fraction.range,
                        "SQL Server percentile requires a numeric literal between 0 and 1");
        throw ParseFailure{};
      }
    }
    take();
    take();
    expect("(");
    expect("ORDER");
    expect("BY");
    const auto key=expression();
    requireScalar(key);
    WindowOrdering ordering;
    ordering.descending=eat("DESC");
    if (!ordering.descending) eat("ASC");
    if (eat("NULLS")) {
      if (sqlServerPercentile) fail("SQL Server WITHIN GROUP does not allow an explicit NULL ordering");
      if (eat("FIRST")) ordering.nulls="FIRST";
      else { expect("LAST"); ordering.nulls="LAST"; }
    }
    expect(")");
    if (mode) call.operands.clear();
    call.operands.push_back(key);
    call.withinGroup=std::make_shared<const WindowOrdering>(std::move(ordering));
    call.range.end=previous().range.end;
    base=node(std::move(call));
  }
  const bool withinDistinct=context_.dialect==Dialect::PostgreSQL &&
      context_.options.calciteExtensions && at("WITHIN") && at("DISTINCT",1);
  if (withinDistinct) {
    take();
    take();
    auto call=context_.ast.expression(base);
    if (call.kind!=ExprKind::Call || call.distinct || call.name.size()!=1 ||
        call.name.front().quoted ||
        asciiUpper(context_.ast.identifier(call.name.front().identifier))!="COUNT" ||
        call.operands.size()!=1 || context_.ast.expression(call.operands.front()).kind!=ExprKind::Star)
      fail("Calcite WITHIN DISTINCT currently supports COUNT(*)",DiagnosticCode::UnsupportedSyntax);
    expect("(");
    const auto start=current().range.begin;
    std::vector<ExprId> keys;
    do {
      if (keys.size()>=8)
        fail("WITHIN DISTINCT key count exceeds eight",DiagnosticCode::ResourceLimit);
      const auto key=expression();
      const auto kind=context_.ast.expression(key).kind;
      if (kind!=ExprKind::Name && kind!=ExprKind::Number && kind!=ExprKind::Cast)
        fail("WITHIN DISTINCT requires an integer column, literal or cast",DiagnosticCode::UnsupportedSyntax);
      keys.push_back(key);
    } while (eat(","));
    expect(")");
    // A native composite is non-NULL for COUNT even when all its fields
    // are NULL. Therefore a nullable key retains its own distinct bucket.
    const SourceRange range{start,previous().range.end};
    call.operands={node({ExprKind::Row,range,"ROW",{},std::move(keys)})};
    call.name.insert(call.name.begin(),{context_.ast.intern("pg_catalog"),false,call.range});
    call.range.end=range.end;
    call.value="withinDistinct";
    call.distinct=true;
    base=node(std::move(call));
  }
  if (eat("FILTER")) {
    if (context_.dialect != Dialect::PostgreSQL && context_.dialect != Dialect::H2 &&
        context_.dialect != Dialect::SQLite)
      fail("FILTER aggregate clauses are unavailable in this dialect baseline");
    if (context_.ast.expression(base).kind != ExprKind::Call)
      fail("FILTER requires an aggregate call");
    expect("(");
    expect("WHERE");
    auto predicate = expression();
    expect(")");
    base =
        node({ExprKind::AggregateFilter,
              {context_.ast.expression(base).range.begin, previous().range.end},
              "",
              {},
              {base, predicate}});
  }
  auto [nullTreatment, valuePosition] = windowCallModifiers(base);
  if (!eat("OVER")) {
    if (sqlServerExact) fail("SQL Server PERCENTILE_CONT/DISC requires OVER after WITHIN GROUP");
    return base;
  }
  if (withinGroup && !sqlServerExact)
    fail("OVER is unavailable for this ordered-set aggregate");
  if (withinDistinct)
    fail("WITHIN DISTINCT does not support OVER",DiagnosticCode::UnsupportedSyntax);
  if (context_.ast.expression(base).kind != ExprKind::Call &&
      context_.ast.expression(base).kind != ExprKind::AggregateFilter)
    fail("OVER requires a function call");
  PendingWindow pending;
  bool copy = at("(");
  if (sqlServerExact && !copy)
    fail("SQL Server PERCENTILE_CONT/DISC requires a parenthesized OVER clause");
  if (copy) {
    pending = windowBody();
    if (sqlServerExact && (pending.parent || !pending.spec.ordering.empty() || !pending.spec.frameUnit.empty()))
      fail("SQL Server PERCENTILE_CONT/DISC allows only PARTITION BY inside OVER");
  } else {
    requireNamedWindows();
    pending.parent = namePart();
    if(context_.dialect==Dialect::PostgreSQL)
      pending.source=WindowSource{windowName(*pending.parent),true,{},0};
  }
  std::vector<ExprId> operands{base};
  operands.insert(operands.end(), pending.keys.begin(), pending.keys.end());
  Expr result{ExprKind::Window,
              {context_.ast.expression(base).range.begin, previous().range.end},
              "",
              {},
              std::move(operands)};
  result.window = pending.spec;
  result.windowNullTreatment = nullTreatment;
  result.windowValuePosition = valuePosition;
  result.windowSource = pending.source;
  if (pending.parent)
    result.value = "window:" + windowName(*pending.parent);
  const auto id = node(std::move(result));
  if (pending.parent) {
    if (windowScopes_.empty())
      fail("named window reference outside SELECT",
           DiagnosticCode::InvalidQueryShape);
    windowScopes_.back()->references.push_back({id, std::move(pending), copy});
  }
  return id;
}
void Parser::windowClause(Statement &) {
  if (!at("WINDOW")) return;
  requireNamedWindows();
  take();
  auto *scope = windowScopes_.back().get();
  do {
    if (scope->names.size() >= 1024)
      fail("named window count limit exceeded", DiagnosticCode::ResourceLimit);
    auto name = namePart();
    const auto key = windowName(name);
    expect("AS");
    auto definition = windowBody();
    if (definition.parent && !isMySqlDialect(context_.dialect) && context_.dialect != Dialect::SQLServer &&
        !scope->definitions.count(windowName(*definition.parent))) {
      if(!deferWindowError(DiagnosticCode::InvalidQueryShape,definition.parent->range,
                          "copied window must refer to an earlier WINDOW definition"))
        fail("copied window must refer to an earlier WINDOW definition",DiagnosticCode::InvalidQueryShape);
    }
    if (!scope->definitions.emplace(key, std::move(definition)).second) {
      if(deferWindowError(DiagnosticCode::DuplicateAlias,name.range,"duplicate window name: "+key)) continue;
      context_.report(DiagnosticCode::DuplicateAlias, name.range,
                      "duplicate window name: " + key);
      throw ParseFailure{};
    }
    scope->names.push_back(name);
  } while (eat(","));
}
void Parser::resolveWindows(Statement &statement) {
  auto *scope = windowScopes_.back().get();
  std::map<std::string, int> state;
  std::function<PendingWindow(const NamePart &, std::size_t)> resolve;
  auto charge = [&](std::size_t count) {
    if (count > context_.options.limits.nodes - expandedWindowOperands_)
      fail("named window expansion limit exceeded",
           DiagnosticCode::ResourceLimit);
    expandedWindowOperands_ += count;
  };
  resolve = [&](const NamePart &name, std::size_t depth) -> PendingWindow {
    checkStop(context_);
    const auto key = windowName(name);
    auto found = scope->definitions.find(key);
    if (found == scope->definitions.end()) {
      if(deferWindowError(DiagnosticCode::InvalidQueryShape,name.range,"window not found in this SELECT scope: "+key)) return {};
      context_.report(DiagnosticCode::InvalidQueryShape, name.range,
                      "window not found in this SELECT scope: " + key);
      throw ParseFailure{};
    }
    if (depth > context_.options.limits.nesting)
      fail("named window inheritance depth exceeded",
           DiagnosticCode::ResourceLimit);
    if (state[key] == 1) {
      if(deferWindowError(DiagnosticCode::InvalidQueryShape,name.range,"cyclic named window inheritance: "+key)) return {};
      context_.report(DiagnosticCode::InvalidQueryShape, name.range,
                      "cyclic named window inheritance: " + key);
      throw ParseFailure{};
    }
    if (state[key] == 2)
      return found->second;
    state[key] = 1;
    auto value = found->second;
    const auto source=value.source;
    if (value.parent)
      value = inheritWindow(value, resolve(*value.parent, depth + 1));
    value.source=source;
    charge(value.keys.size());
    found->second = value;
    state[key] = 2;
    return value;
  };
  for (const auto &name : scope->names) {
    auto value = resolve(name, 0);
    statement.namedWindows.push_back({name, value.spec, value.keys,value.source});
  }
  for (const auto &ref : scope->references) {
    auto value = resolve(*ref.window.parent, 0);
    if (ref.copy)
      value = inheritWindow(ref.window, value);
    charge(value.keys.size());
    auto &expression = context_.ast.mutableExpression(ref.expression);
    const auto base = expression.operands.front();
    expression.window = value.spec;
    expression.operands = {base};
    expression.operands.insert(expression.operands.end(), value.keys.begin(),
                               value.keys.end());
  }
}

bool Parser::queryAhead(std::size_t ahead) const {
  while (at("(", ahead) && ahead < context_.options.limits.nesting)
    ++ahead;
  return at("SELECT", ahead) || at("WITH", ahead) ||
         ((context_.options.extension == SqlExtension::DuckDb ||
           context_.options.extension == SqlExtension::FabricWarehouse) && at("FROM", ahead)) ||
         tableQueryAhead(ahead) ||
         valuesQueryAhead(ahead);
}
bool Parser::mysqlParenthesizedScalarQueryAhead() {
  if (context_.dialect != Dialect::MySQL || context_.options.extension != SqlExtension::None ||
      !at("(") || !queryAhead(1))
    return false;
  if (mysqlClosingParens_.empty()) mysqlClosingParens_.resize(tokens_.size());
  if (!mysqlClosingParens_[cursor_]) {
    std::vector<std::size_t> openings;
    for (auto index = cursor_; index < tokens_.size(); ++index) {
      if ((index & 255u) == 0) checkStop(context_);
      const auto ahead = index - cursor_;
      if (tokens_[index].kind == TokenKind::End || at(";", ahead)) break;
      if (at("(", ahead)) {
        if (const auto end = mysqlClosingParens_[index]; end && end < tokens_.size()) index = end;
        else openings.push_back(index);
      } else if (at(")", ahead)) {
        mysqlClosingParens_[openings.back()] = index;
        openings.pop_back();
        if (openings.empty()) break;
      }
    }
    for (const auto open : openings) mysqlClosingParens_[open] = tokens_.size();
  }
  const auto end = mysqlClosingParens_[cursor_];
  if (end >= tokens_.size()) return false;
  const auto next = end + 1 - cursor_;
  // An arithmetic or row expression can also begin with a nested SELECT.
  return at("ORDER", next) || at("LIMIT", next) || at("UNION", next) || at("INTERSECT", next) ||
      at("EXCEPT", next) || at("FOR", next) || at("LOCK", next);
}
bool Parser::tableQueryAhead(std::size_t ahead) const {
  return (context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::MySQL ||
          context_.dialect == Dialect::H2 || context_.dialect == Dialect::Trino) && at("TABLE", ahead);
}
bool Parser::valuesQueryAhead(std::size_t ahead) const {
  return (context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::SQLite ||
          context_.dialect == Dialect::MySQL || context_.dialect == Dialect::H2 ||
          context_.dialect == Dialect::Db2 || context_.dialect == Dialect::Trino ||
          context_.dialect == Dialect::Kylin || context_.dialect == Dialect::Drill || context_.dialect == Dialect::Druid) && at("VALUES", ahead);
}
int Parser::setPrecedence() const {
  if (at("INTERSECT"))
    return context_.options.extension != SqlExtension::MariaDbOracle &&
        intersectBindsTighter(context_.dialect) ? 20 : 10;
  if (at("UNION") || at("EXCEPT") || at("MINUS"))
    return 10;
  return 0;
}
Statement Parser::setTail(Statement left, int minimum, bool mysqlOuterResult, std::size_t mySqlCteBase,
                          bool setDestinationAllowed) {
  while (setPrecedence() && setPrecedence() >= minimum) {
    const auto precedence = setPrecedence();
    const auto token = take();
    const auto op = asciiUpper(token.value);
    const auto dialect = context_.dialect;
    const DialectProfile profile{dialect, context_.options.extension};
    const auto oracleModern = featureStatus(dialect, context_.options, SqlFeature::OracleModernSetOperators);
    const auto indicate = [&](std::string message, DiagnosticCode code) {
      context_.report(code, token.range, std::move(message));
      throw ParseFailure{};
    };
    if (left.mysqlFileOutput || left.mysqlSelectInto)
      indicate("INTO belongs to the final operand or end of a set query", DiagnosticCode::InvalidQueryShape);
    if (dialect == Dialect::Firebird && op != "UNION")
      indicate("Firebird set queries support UNION only", DiagnosticCode::ExpectedToken);
    if (op == "MINUS") {
      if (profile.extension == SqlExtension::H2Strict || profile.extension == SqlExtension::H2Postgres ||
          profile.extension == SqlExtension::H2MsSqlServer ||
          h2MySqlFamilyMode(profile.extension))
        indicate("this H2 mode uses EXCEPT in place of MINUS", DiagnosticCode::UnsupportedSyntax);
      if (profile.extension == SqlExtension::MariaDbOracle) {
        if (!context_.options.mariaDbAtLeast(10, 6))
          indicate("MINUS in MariaDB Oracle mode requires MariaDB 10.6 or later", DiagnosticCode::UnsupportedVersion);
      } else if (dialect != Dialect::Oracle && dialect != Dialect::H2 && dialect != Dialect::OceanBase &&
                 profile.extension != SqlExtension::EdbAdvancedServer) {
        indicate("MINUS set operator is not enabled in this SQL dialect", DiagnosticCode::UnsupportedSyntax);
      }
    }
    if (op == "EXCEPT" && dialect == Dialect::Oracle && profile.extension != SqlExtension::Dameng &&
        oracleModern != FeatureStatus::Available)
      indicate("Oracle EXCEPT requires native Oracle 21c or later; use MINUS for distinct results",
               oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                  : DiagnosticCode::UnsupportedSyntax);
    const auto kind = op == "UNION" ? SetKind::Union : op == "INTERSECT" ? SetKind::Intersect : SetKind::Except;
    if (dialect == Dialect::MySQL && kind != SetKind::Union &&
        featureStatus(dialect, context_.options, SqlFeature::MySqlIntersectExcept) == FeatureStatus::RequiresNewerVersion)
      indicate("INTERSECT and EXCEPT require MySQL 8.0.31 or later", DiagnosticCode::UnsupportedVersion);
    const bool oracleQuantifier = dialect == Dialect::Oracle && profile.extension != SqlExtension::Dameng;
    const bool edbMinus = profile.extension == SqlExtension::EdbAdvancedServer && op == "MINUS";
    const auto allowAll = !edbMinus && supportsSetAll(profile, kind) &&
        (!oracleQuantifier || kind == SetKind::Union || oracleModern == FeatureStatus::Available);
    const auto allowDistinct = !edbMinus && supportsExplicitSetDistinct(profile, kind) &&
        (!oracleQuantifier || oracleModern == FeatureStatus::Available);
    const auto offer = [&](bool quantifier) {
      if (!completionNameAhead()) return;
      auto &site = *nameCompletionProbe_;
      site.keywords = {"SELECT"};
      if (dialect != Dialect::SQLite) site.keywords.emplace_back("(");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2 || dialect == Dialect::Trino)
        site.keywords.emplace_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite ||
          dialect == Dialect::H2 || dialect == Dialect::Db2 || dialect == Dialect::Trino)
        site.keywords.emplace_back("VALUES");
      if (quantifier && allowAll) site.keywords.emplace_back("ALL");
      if (quantifier && allowDistinct) site.keywords.emplace_back("DISTINCT");
      site.keywordPunctuation = true;
    };
    offer(true);
    const bool all = eat("ALL");
    if (all && !allowAll) {
      if (edbMinus) indicate("EDB MINUS does not accept ALL", DiagnosticCode::ExpectedToken);
      if (dialect == Dialect::H2) fail("H2 only permits ALL with UNION");
      indicate("ALL is unavailable for this set operator on the selected server",
               oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                  : DiagnosticCode::UnsupportedSyntax);
    }
    const bool distinct = at("DISTINCT");
    if (distinct) {
      if (all || !allowDistinct)
        fail("DISTINCT is unavailable after this set operator or quantifier",
             !all && oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                         : DiagnosticCode::ExpectedToken);
      take();
    }
    if (all || distinct) offer(false);
    Statement right;
    if (eat("(")) {
      if (context_.dialect == Dialect::SQLite)
        fail("SQLite set operands require a SELECT/derived-query wrapper, not "
             "direct parentheses",
             DiagnosticCode::UnsupportedSyntax);
      right = select(true, false, false, mysqlOuterResult, mySqlCteBase);
      if ((right.mysqlSelectInto && right.mysqlSelectInto->placement != MySqlIntoPlacement::Projection) ||
          (right.mysqlFileOutput && right.mysqlFileOutput->placement != MySqlIntoPlacement::Projection)) {
        const auto origin = right.mysqlSelectInto ? right.mysqlSelectInto->origin : right.mysqlFileOutput->origin;
        context_.report(DiagnosticCode::InvalidQueryShape, origin,
                        "a trailing INTO belongs outside the parenthesized set operand");
        throw ParseFailure{};
      }
      expect(")");
    } else {
      if (!at("SELECT") && !tableQueryAhead() && !valuesQueryAhead())
        fail("expected query operand after set operator");
      right = select(false, true, true, false, mySqlCteBase, {}, setDestinationAllowed);
    }
    if ((right.mysqlFileOutput || right.mysqlSelectInto) && setPrecedence())
      fail("INTO belongs to the final operand or end of a set query", DiagnosticCode::InvalidQueryShape);
    if (setPrecedence() > precedence)
      right = setTail(std::move(right), precedence + 1, mysqlOuterResult, mySqlCteBase, setDestinationAllowed);
    Statement parent;
    parent.kind = StatementKind::Select;
    parent.range = {left.range.begin, right.range.end};
    parent.mysqlSelectInto = std::move(right.mysqlSelectInto);
    parent.mysqlFileOutput = std::move(right.mysqlFileOutput);
    if (setDestinationAllowed) {
      const bool leftDestination = left.ddl && left.ddl->fabricWarehouseTable &&
                                   left.ddl->fabricWarehouseTable->selectInto;
      const bool rightDestination = right.ddl && right.ddl->fabricWarehouseTable &&
                                    right.ddl->fabricWarehouseTable->selectInto;
      if (leftDestination && rightDestination) {
        context_.report(DiagnosticCode::InvalidQueryShape, *right.ddl->fabricWarehouseTable->selectInto,
                        "Fabric Warehouse set queries allow only one SELECT INTO destination");
        throw ParseFailure{};
      }
      if (leftDestination) parent.ddl = std::exchange(left.ddl, std::nullopt);
      if (rightDestination) parent.ddl = std::exchange(right.ddl, std::nullopt);
    }
    if (left.ddl && left.ddl->sapAseSelectInto) {
      parent.ddl = std::move(left.ddl);
      left.ddl.reset();
    }
    SetOperation set;
    set.kind = kind;
    set.all = all;
    set.origin = token.range;
    set.left = storeQuery(std::move(left));
    set.right = storeQuery(std::move(right));
    parent.setOperation = set;
    syntaxNode();
    left = std::move(parent);
  }
  return left;
}

ExprId Parser::caseExpression(std::size_t begin) {
  std::vector<ExprId> operands;
  const bool simple = !at("WHEN");
  if (simple)
    operands.push_back(expression());
  expect("WHEN");
  do {
    operands.push_back(expression());
    expect("THEN");
    operands.push_back(expression());
  } while (eat("WHEN"));
  const bool hasElse = eat("ELSE");
  if (hasElse)
    operands.push_back(expression());
  expect("END");
  Expr e{ExprKind::Case,
         {begin, previous().range.end},
         simple ? "simple" : "searched",
         {},
         std::move(operands)};
  e.explicitElse = hasElse;
  return node(std::move(e));
}
} // namespace navidog::sql::compiler
