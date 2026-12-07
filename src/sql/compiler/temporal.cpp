#include "parser.hpp"
#include "firebird_temporal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
#include <set>

namespace quesail::sql::compiler {
namespace {
constexpr std::array<const char *,7> fields={"","YEAR","MONTH","DAY","HOUR","MINUTE","SECOND"};
constexpr std::array<int, 7> trinoLeadingPrecision = {0, 9, 10, 9, 10, 12, 13};
constexpr std::array<const char *,21> units={"","YEAR","QUARTER","MONTH","WEEK","DAY","HOUR","MINUTE","SECOND","MICROSECOND","YEAR_MONTH","DAY_HOUR","DAY_MINUTE","DAY_SECOND","HOUR_MINUTE","HOUR_SECOND","MINUTE_SECOND","DAY_MICROSECOND","HOUR_MICROSECOND","MINUTE_MICROSECOND","SECOND_MICROSECOND"};
IntervalField field(std::string text) {
  text=asciiUpper(text);for(std::size_t i=1;i<fields.size();++i)if(text==fields[i])return static_cast<IntervalField>(i);
  return IntervalField::None;
}
IntervalUnit unit(std::string text) {
  text=asciiUpper(text);for(std::size_t i=1;i<units.size();++i)if(text==units[i])return static_cast<IntervalUnit>(i);
  return IntervalUnit::None;
}
}
const char *intervalFieldName(IntervalField f) {const auto i=static_cast<std::size_t>(f);return i<fields.size()?fields[i]:"";}
const char *intervalUnitName(IntervalUnit u) {const auto i=static_cast<std::size_t>(u);return i<units.size()?units[i]:"";}
std::string validateIntervalSpec(const IntervalSpec &s,Dialect d) {
  const bool my=isMySqlDialect(d);
  const bool pg=d==Dialect::PostgreSQL,ora=d==Dialect::Oracle,h2=d==Dialect::H2,trino=d==Dialect::Trino;
  const bool hsql = d == Dialect::HsqlDb;
  const bool flink = d == Dialect::Flink;
  const bool vertica = d == Dialect::Vertica;
  if(!my && !pg && !ora && !h2 && !trino && !flink && !hsql && !vertica && d != Dialect::Netezza)return "interval syntax is unavailable in target dialect";
  if(static_cast<unsigned>(s.leading)>static_cast<unsigned>(IntervalField::Second) ||
     static_cast<unsigned>(s.trailing)>static_cast<unsigned>(IntervalField::Second) ||
     static_cast<unsigned>(s.mysqlUnit)>static_cast<unsigned>(IntervalUnit::SecondMicrosecond))return "invalid interval unit";
  if(my) {
    if(s.mysqlUnit==IntervalUnit::None || s.leading!=IntervalField::None || s.trailing!=IntervalField::None || s.leadingPrecision || s.fractionalPrecision || s.prefixPrecision)return "invalid MySQL interval qualifier";
    return {};
  }
  if(s.mysqlUnit!=IntervalUnit::None)return "MySQL interval unit in literal qualifier";
  const auto maximumLeading = trino ? trinoLeadingPrecision[static_cast<std::size_t>(s.leading)] : h2 ? 18 : 9;
  if(s.leadingPrecision && (!(ora || h2 || trino || hsql) || *s.leadingPrecision<(h2 || trino || hsql ? 1 : 0) || *s.leadingPrecision>maximumLeading))return "invalid interval leading precision";
  if(s.fractionalPrecision && (*s.fractionalPrecision<0 || *s.fractionalPrecision>(trino?12:pg?6:9)))return "invalid interval fractional precision";
  if(s.prefixPrecision && (!pg || !s.fractionalPrecision))return "invalid interval prefix precision";
  if(ora && s.leading==IntervalField::None)return "Oracle interval requires a leading field";
  if(h2 && s.leading==IntervalField::None)return "H2 interval requires a leading field";
  if (trino && s.leading == IntervalField::None) return "Trino interval requires a leading field";
  if (hsql && s.leading == IntervalField::None) return "HyperSQL interval requires a leading field";
  if (flink && s.leading == IntervalField::None) return "Flink interval requires a leading field";
  if(s.trailing!=IntervalField::None &&
     (s.leading==IntervalField::None || s.trailing<=s.leading || (s.leading<=IntervalField::Month && s.trailing>IntervalField::Month)))return "invalid interval field range";
  const auto end=s.trailing==IntervalField::None?s.leading:s.trailing;
  if(s.fractionalPrecision && end!=IntervalField::Second && !(pg && s.prefixPrecision && end==IntervalField::None))return "interval fractional precision requires SECOND";
  if(ora && s.leading==IntervalField::Second && s.fractionalPrecision && !s.leadingPrecision)return "Oracle leading SECOND requires leading precision before fractional precision";
  if(h2 && s.leading==IntervalField::Second && s.fractionalPrecision && !s.leadingPrecision)return "H2 leading SECOND requires leading precision before fractional precision";
  if(trino && s.leading==IntervalField::Second && s.fractionalPrecision && !s.leadingPrecision)return "Trino leading SECOND requires leading precision before fractional precision";
  return {};
}
bool validExtractField(std::string_view field,Dialect d) {
  const auto spelling=std::string(field);
  static const std::set<std::string> pg={"CENTURY","DAY","DECADE","DOW","DOY","EPOCH","HOUR","ISODOW","ISOYEAR","JULIAN","MICROSECONDS","MILLENNIUM","MILLISECONDS","MINUTE","MONTH","QUARTER","SECOND","TIMEZONE","TIMEZONE_HOUR","TIMEZONE_MINUTE","WEEK","YEAR"};
  static const std::set<std::string> oracle={"YEAR","MONTH","DAY","HOUR","MINUTE","SECOND","TIMEZONE_HOUR","TIMEZONE_MINUTE","TIMEZONE_REGION","TIMEZONE_ABBR"};
  if(d==Dialect::PostgreSQL)return pg.count(spelling);
  if(d==Dialect::Oracle)return oracle.count(spelling);
  if (d == Dialect::H2) {
    static constexpr std::string_view h2Fields[]{
        "YEAR", "MONTH", "DAY", "HOUR", "MINUTE", "SECOND",
        "TIMEZONE_HOUR", "TIMEZONE_MINUTE", "TIMEZONE_SECOND",
        "MILLENNIUM", "CENTURY", "DECADE", "QUARTER", "MILLISECOND",
        "MICROSECOND", "NANOSECOND", "DAY_OF_YEAR", "ISO_DAY_OF_WEEK",
        "ISO_WEEK", "ISO_WEEK_YEAR", "DAY_OF_WEEK", "WEEK", "WEEK_YEAR",
        "EPOCH", "DOW", "DOY", "ISODOW", "ISOYEAR"};
    return std::find(std::begin(h2Fields), std::end(h2Fields), field) != std::end(h2Fields);
  }
  if (d == Dialect::MonetDb)
    return field == "CENTURY" || field == "DECADE" || field == "YEAR" ||
           field == "QUARTER" || field == "MONTH" || field == "WEEK" ||
           field == "DAY" || field == "DOW" || field == "DOY" ||
           field == "HOUR" || field == "MINUTE" || field == "SECOND";
  if (d == Dialect::Firebird)
    return std::find(firebirdExtractFields.begin(), firebirdExtractFields.end(), field) != firebirdExtractFields.end() ||
           std::find(firebirdTimeZoneExtractFields.begin(), firebirdTimeZoneExtractFields.end(), field) !=
               firebirdTimeZoneExtractFields.end();
  if(isMySqlDialect(d))return unit(spelling)!=IntervalUnit::None;
  return false;
}
bool Parser::intervalAhead() const {
  if(!at("INTERVAL"))return false;
  if (ddlGrammar().postgres)
    return at("(",1) || (cursor_+1<tokens_.size() && tokens_[cursor_+1].kind==TokenKind::String);
  if(!dmlGrammar().mysql)return true;
  // INTERVAL(a,b,...) is also a MySQL scalar function. An expression followed
  // by a unit belongs to the temporal grammar instead of the function grammar.
  if(!at("(",1))return true;
  std::size_t depth=0;
  for(std::size_t i=cursor_+1;i<tokens_.size();++i) {
    if(tokens_[i].value=="(")++depth;
    else if(tokens_[i].value==")" && --depth==0)
      return i+1<tokens_.size() && unit(tokens_[i+1].value)!=IntervalUnit::None;
    if(tokens_[i].kind==TokenKind::End)break;
  }
  return false;
}
IntervalUnit Parser::mySqlIntervalUnit() {
  const auto found = current().kind == TokenKind::Word ? unit(current().value) : IntervalUnit::None;
  if (found == IntervalUnit::None) fail("expected MySQL interval unit");
  take();
  return found;
}
IntervalSpec Parser::trinoIntervalQualifier() {
  IntervalSpec qualifier;
  const auto intervalField = [&] {
    const auto value = current().kind == TokenKind::Word ? field(current().value) : IntervalField::None;
    if (value == IntervalField::None) fail("expected a Trino interval field");
    take();
    return value;
  };
  const auto precision = [&] {
    if (featureStatus(context_.dialect, context_.options, SqlFeature::TrinoIntervalPrecision) != FeatureStatus::Available)
      fail("Trino interval precision requires release 484 or newer", DiagnosticCode::UnsupportedVersion);
    if (current().kind != TokenKind::Number || current().value.size() > 2 ||
        current().value.find_first_not_of("0123456789") != std::string::npos)
      fail("Trino interval precision must be an integer");
    return std::stoi(take().value);
  };
  qualifier.leading = intervalField();
  if (eat("(")) {
    qualifier.leadingPrecision = precision();
    if (qualifier.leading == IntervalField::Second && eat(",")) qualifier.fractionalPrecision = precision();
    expect(")");
  }
  if (eat("TO")) {
    qualifier.trailing = intervalField();
    if (qualifier.trailing == IntervalField::Second && eat("(")) {
      qualifier.fractionalPrecision = precision();
      expect(")");
    }
  }
  if (const auto error = validateIntervalSpec(qualifier, Dialect::Trino); !error.empty()) fail(error);
  return qualifier;
}
ExprId Parser::intervalExpression() {
  const auto begin=take().range.begin;IntervalSpec spec;
  Expr result;result.kind=ExprKind::Interval;result.range.begin=begin;
  if(dmlGrammar().mysql) {
    result.operands.push_back(expression());requireScalar(result.operands.back());
    spec.mysqlUnit=mySqlIntervalUnit();
  } else if (context_.dialect == Dialect::Trino) {
    const bool negative = eat("-");
    if (!negative) eat("+");
    if (current().kind != TokenKind::String) fail("INTERVAL literal requires a string value");
    result.value = take().value;
    if (negative) {
      if (!result.value.empty() && result.value.front() == '-') result.value.erase(0, 1);
      else if (!result.value.empty() && result.value.front() == '+') result.value.front() = '-';
      else result.value.insert(result.value.begin(), '-');
    }
    spec = trinoIntervalQualifier();
  } else {
    const bool h2 = context_.dialect == Dialect::H2;
    const bool hsql = context_.dialect == Dialect::HsqlDb;
    const bool standardPrecision = ddlGrammar().oracle || h2 || hsql;
    if (!ddlGrammar().postgres && !standardPrecision && context_.dialect != Dialect::Flink &&
        context_.dialect != Dialect::Netezza && context_.dialect != Dialect::Vertica)
      fail("INTERVAL literals are unavailable in this dialect",DiagnosticCode::ExpectedToken);
    auto precision=[&](int maximum) {
      if(current().kind!=TokenKind::Number || current().value.empty() || current().value.size()>2 ||
         current().value.find_first_not_of("0123456789")!=std::string::npos)
        fail("expected an integer interval precision");
      const auto p=std::stoi(take().value);if(p>maximum)fail("interval precision is outside this dialect's supported range");return p;
    };
    if(ddlGrammar().postgres && eat("(")) {
      spec.prefixPrecision=true;spec.fractionalPrecision=precision(6);expect(")");
    }
    const bool negative = (h2 || hsql) && eat("-");
    if ((h2 || hsql) && !negative) eat("+");
    if(current().kind!=TokenKind::String)fail("INTERVAL literal requires a string value");
    result.value=take().value;
    if (negative) {
      if (!result.value.empty() && result.value.front() == '-') result.value.erase(0, 1);
      else if (!result.value.empty() && result.value.front() == '+') result.value.front() = '-';
      else result.value.insert(result.value.begin(), '-');
    }
    spec.leading=current().kind == TokenKind::Word ? field(current().value) : IntervalField::None;
    if(spec.leading!=IntervalField::None) {
      take();
      if(standardPrecision && eat("(")) {
        spec.leadingPrecision=precision(h2?18:9);
        if(eat(",")) {
          if(spec.leading!=IntervalField::Second)fail("two precisions require a leading SECOND field");
          spec.fractionalPrecision=precision(9);
        }
        expect(")");
      }
      if(eat("TO")) {
        spec.trailing=current().kind == TokenKind::Word ? field(current().value) : IntervalField::None;
        if(spec.trailing==IntervalField::None)fail("expected a trailing interval field");
        take();
        const auto a=static_cast<int>(spec.leading),b=static_cast<int>(spec.trailing);
        if(b<=a || (a<=static_cast<int>(IntervalField::Month) && b>static_cast<int>(IntervalField::Month)))
          fail("interval trailing field must be less significant and in the same year-month / day-time group");
      }
      if(ddlGrammar().postgres && eat("(")) {
        if(spec.prefixPrecision)fail("duplicate interval fractional precision");
        if((spec.trailing==IntervalField::None?spec.leading:spec.trailing)!=IntervalField::Second)
          fail("PostgreSQL interval precision requires a SECOND field");
        spec.fractionalPrecision=precision(6);expect(")");
      } else if(standardPrecision && spec.trailing!=IntervalField::None && eat("(")) {
        if(spec.trailing!=IntervalField::Second)fail("trailing interval precision requires SECOND");
        spec.fractionalPrecision=precision(9);expect(")");
      }
      if(spec.prefixPrecision && spec.trailing!=IntervalField::Second && spec.leading!=IntervalField::Second)
        fail("PostgreSQL interval fractional precision requires a SECOND field");
    } else if(ddlGrammar().oracle)fail("Oracle interval literal requires leading YEAR, MONTH, DAY, HOUR, MINUTE or SECOND");
  }
  if(const auto error=validateIntervalSpec(spec,context_.dialect);!error.empty())fail(error);
  result.interval=std::make_shared<const IntervalSpec>(std::move(spec));
  result.range.end=previous().range.end;return node(std::move(result));
}
void Parser::intervalTypeTail(BasicTypeSpec<QualifiedName> &type) {
  if (context_.dialect == Dialect::Trino) {
    type.intervalType = std::make_shared<const IntervalSpec>(trinoIntervalQualifier());
    return;
  }
  const bool h2 = context_.dialect == Dialect::H2;
  const bool standardPrecision = ddlGrammar().oracle || h2;
  if(!ddlGrammar().postgres && !standardPrecision)fail("INTERVAL types are unavailable in this dialect",DiagnosticCode::ExpectedToken);
  IntervalSpec spec;
  auto precision=[&](int maximum) {
    if(current().kind!=TokenKind::Number || current().value.empty() || current().value.size()>2 || current().value.find_first_not_of("0123456789")!=std::string::npos)
      fail("expected an integer interval type precision");
    const auto value=std::stoi(take().value);if(value>maximum)fail("interval type precision is outside this dialect's supported range");return value;
  };
  if(ddlGrammar().postgres && eat("(")) {spec.prefixPrecision=true;spec.fractionalPrecision=precision(6);expect(")");}
  spec.leading=field(current().value);
  if(spec.leading!=IntervalField::None) {
    if(spec.prefixPrecision)fail("PostgreSQL interval type precision must follow field qualifiers");
    take();
    if(standardPrecision && eat("(")) {
      spec.leadingPrecision=precision(h2?18:9);
      if (h2 && spec.leading==IntervalField::Second && eat(",")) spec.fractionalPrecision=precision(9);
      expect(")");
    }
    if(eat("TO")) {
      spec.trailing=field(current().value);if(spec.trailing==IntervalField::None)fail("expected trailing interval type field");take();
    }
    if(eat("(")) {
      const auto end=spec.trailing==IntervalField::None?spec.leading:spec.trailing;
      if(end!=IntervalField::Second || (h2 && spec.trailing==IntervalField::None))fail("interval type fractional precision requires a trailing SECOND field");
      spec.fractionalPrecision=precision(standardPrecision?9:6);expect(")");
    }
  }
  if(ddlGrammar().oracle && !((spec.leading==IntervalField::Year && spec.trailing==IntervalField::Month) || (spec.leading==IntervalField::Day && spec.trailing==IntervalField::Second)))
    fail("Oracle interval type requires YEAR TO MONTH or DAY TO SECOND");
  if(const auto error=validateIntervalSpec(spec,context_.dialect);!error.empty())fail(error);
  type.intervalType=std::make_shared<const IntervalSpec>(std::move(spec));
}
ExprId Parser::extractExpression() {
  const auto begin=take().range.begin;
  if(ddlGrammar().sqlserver || ddlGrammar().sqlite)
    fail("EXTRACT syntax is unavailable in this dialect",DiagnosticCode::ExpectedToken);
  expect("(");
  const auto part=current();
  if(part.kind!=TokenKind::Word && part.kind!=TokenKind::String)fail("expected EXTRACT field");
  const auto spelling=asciiUpper(part.value);
  const bool valid=validExtractField(spelling,context_.dialect);
  if(!valid || (part.kind==TokenKind::String && !ddlGrammar().postgres && context_.dialect != Dialect::H2))fail("invalid EXTRACT field for this dialect");
  if (context_.dialect == Dialect::Firebird &&
      (spelling == "TIMEZONE_HOUR" || spelling == "TIMEZONE_MINUTE") &&
      featureStatus(context_.dialect, context_.options, SqlFeature::AtTimeZone) != FeatureStatus::Available)
    fail("Firebird EXTRACT of a time zone field requires Firebird 4 or later", DiagnosticCode::UnsupportedVersion);
  take();expect("FROM");auto value=expression();requireScalar(value);expect(")");
  return node({ExprKind::Extract,{begin,previous().range.end},spelling,{}, {value}});
}
} // namespace quesail::sql::compiler
