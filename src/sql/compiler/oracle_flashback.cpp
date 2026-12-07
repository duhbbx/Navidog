#include "parser.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>

namespace quesail::sql::compiler {
bool Parser::oracleFlashbackAhead() const {
  return context_.dialect == Dialect::Oracle &&
         ((at("AS") && at("OF", 1)) || (at("VERSIONS") && at("BETWEEN", 1)));
}
void Parser::oracleFlashbackClause(TableSource &table, bool readable) {
  if (context_.dialect != Dialect::Oracle) return;
  using Site = OracleFlashbackCompletion;
  using Unit = OracleFlashbackUnit;
  const auto note = [&](std::initializer_list<const char *> phrases, Site site = Site::Clause) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->oracleFlashback = site;
    nameCompletionProbe_->keywords.assign(phrases.begin(), phrases.end());
  };
  if (readable)
    note({"AS OF SCN", "AS OF TIMESTAMP", "VERSIONS BETWEEN SCN", "VERSIONS BETWEEN TIMESTAMP"}, Site::OptionalClause);
  if (readable && at("AS") && nameCompletionProbe_ &&
      tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin == nameCompletionProbe_->offset) {
    take();
    note({"OF"});
    return;
  }
  if (readable && at("VERSIONS") && nameCompletionProbe_ &&
      tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin == nameCompletionProbe_->offset) {
    take();
    note({"BETWEEN SCN", "BETWEEN TIMESTAMP"});
    return;
  }
  if (!oracleFlashbackAhead()) return;
  if (!readable)
    fail("Oracle flashback syntax requires a read-only row source", DiagnosticCode::InvalidQueryShape);

  OracleFlashback specification;
  specification.origin.begin = current().range.begin;
  const auto unit = [&] {
    note({"SCN", "TIMESTAMP"});
    if (eat("SCN")) return Unit::Scn;
    if (eat("TIMESTAMP")) return Unit::Timestamp;
    fail("Oracle flashback requires SCN or TIMESTAMP");
  };
  const auto bound = [&](Unit kind, Site scn, Site time) {
    struct Restore {
      Site &active;
      Site previous;
      ~Restore() { active = previous; }
    } restore{oracleFlashbackExpression_, oracleFlashbackExpression_};
    oracleFlashbackExpression_ = kind == Unit::Scn ? scn : time;
    // AND at this level separates the VERSIONS BETWEEN endpoints.
    const auto id = expression(precedence("AND") + 1);
    requireScalar(id);
    return id;
  };
  while (oracleFlashbackAhead()) {
    const auto start = current().range.begin;
    if (eat("AS")) {
      if (specification.asOf) fail("AS OF may appear only once for this row source");
      expect("OF");
      const auto kind = unit();
      const auto value = bound(kind, Site::Scn, Site::Time);
      specification.asOf = OracleFlashbackPoint{kind, value, {start, previous().range.end}};
    } else {
      if (specification.versions) fail("VERSIONS BETWEEN may appear only once for this row source");
      expect("VERSIONS");
      expect("BETWEEN");
      const auto kind = unit();
      const auto lower = eat("MINVALUE") ? ExprId{} : bound(kind, Site::LowerScn, Site::LowerTime);
      note({"AND"});
      expect("AND");
      const auto upper = eat("MAXVALUE") ? ExprId{} : bound(kind, Site::UpperScn, Site::UpperTime);
      specification.versions = OracleVersionRange{kind, lower, upper, {start, previous().range.end}};
    }
  }
  specification.origin.end = previous().range.end;
  if (!specification.asOf) note({"AS OF SCN", "AS OF TIMESTAMP"}, Site::OptionalClause);
  if (!specification.versions) note({"VERSIONS BETWEEN SCN", "VERSIONS BETWEEN TIMESTAMP"}, Site::OptionalClause);
  table.oracleFlashback = specification;
}

const std::array<std::string_view, 6> &oracleVersionColumnNames() {
  static constexpr std::array<std::string_view, 6> names{
      "VERSIONS_STARTSCN", "VERSIONS_ENDSCN", "VERSIONS_STARTTIME", "VERSIONS_ENDTIME",
      "VERSIONS_XID", "VERSIONS_OPERATION"};
  return names;
}
std::optional<SqlType> oracleVersionColumnType(std::string_view name) {
  const auto &columns = oracleVersionColumnNames();
  const auto found = std::find(columns.begin(), columns.end(), name);
  if (found == columns.end()) return {};
  const auto index = found - columns.begin();
  const auto declared = index < 2 ? "NUMBER" : index < 4 ? "TIMESTAMP" :
                        index == 4 ? "RAW(8)" : "VARCHAR2(1)";
  auto type = catalogTypeFromText(Dialect::Oracle, declared).value_or(SqlType{});
  type.nullability = Nullability::Nullable;
  return type;
}

namespace {
struct LiteralScn {
  bool positive = false;
  bool integral = true;
  std::optional<std::uint64_t> integer;
};
std::optional<LiteralScn> exactScnLiteral(const ModelStatement &q, ExprId id) {
  const auto *expression = &q.expressions.at(id);
  bool negative = false;
  if (expression->kind == ExprKind::Unary && !expression->operands.empty() &&
      (expression->value == "+" || expression->value == "-")) {
    negative = expression->value == "-";
    expression = &q.expressions.at(expression->operands.front());
  }
  if (expression->kind != ExprKind::Number || expression->value.size() > 128) return {};
  auto text = std::string_view(expression->value);
  const auto exponentPosition = text.find_first_of("eE");
  int exponent = 0;
  if (exponentPosition != std::string_view::npos) {
    auto digits = text.substr(exponentPosition + 1);
    if (!digits.empty() && digits.front() == '+') digits.remove_prefix(1);
    const auto *end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != end || exponent < -1000 || exponent > 1000) return {};
    text = text.substr(0, exponentPosition);
  }
  const auto point = text.find('.');
  std::string digits(text);
  if (point != std::string::npos) {
    exponent -= static_cast<int>(text.size() - point - 1);
    digits.erase(point, 1);
  }
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return LiteralScn{};
  digits.erase(0, first);
  while (digits.back() == '0') {
    digits.pop_back();
    ++exponent;
  }
  LiteralScn result{!negative, exponent >= 0, {}};
  if (result.positive && result.integral && digits.size() + std::size_t(exponent) <= 20) {
    digits.append(std::size_t(exponent), '0');
    std::uint64_t integer = 0;
    const auto *end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, integer);
    if (parsed.ec == std::errc{} && parsed.ptr == end) result.integer = integer;
  }
  return result;
}

void validateBound(Compilation &c, const ModelStatement &q, ExprId id,
                   OracleFlashbackUnit unit, bool point) {
  if (!id) return;
  const auto &root = q.expressions.at(id);
  const auto report = [&](SourceRange range, const char *message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, message);
  };
  if (root.kind == ExprKind::Null || (root.kind == ExprKind::String && root.value.empty())) {
    report(root.origin, "Oracle flashback bounds cannot be NULL");
    return;
  }
  std::vector<ExprId> work{id};
  while (!work.empty()) {
    checkStop(c);
    const auto &e = q.expressions.at(work.back());
    work.pop_back();
    if (point && e.query) {
      report(e.origin, "AS OF cannot use subqueries");
      return;
    }
    if (e.kind == ExprKind::Name && !e.localSymbol) {
      report(e.origin, "Oracle flashback bounds cannot reference a row column");
      return;
    }
    if (e.kind == ExprKind::Window || e.kind == ExprKind::AggregateFilter ||
        callKind(e, Dialect::Oracle) == RoutineKind::Aggregate) {
      report(e.origin, "Oracle flashback bounds cannot use aggregate or window expressions");
      return;
    }
    work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
  const auto &type = c.model.types.get(root.sqlType);
  const bool scn = unit == OracleFlashbackUnit::Scn;
  bool valid = !type.arrayDimensions;
  if (scn) {
    valid &= type.family == TypeFamily::Unknown || type.family == TypeFamily::Null ||
             type.family == TypeFamily::Integer || type.family == TypeFamily::Numeric ||
             type.family == TypeFamily::Decimal || type.family == TypeFamily::Floating ||
             type.family == TypeFamily::String || type.family == TypeFamily::Character ||
             type.family == TypeFamily::VarCharacter;
  } else {
    valid &= type.family == TypeFamily::Unknown || type.family == TypeFamily::Null ||
             type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp;
  }
  if (!valid)
    report(root.origin, scn ? "Oracle flashback SCN must be numeric" : "Oracle flashback requires a DATE or TIMESTAMP value");
  if (scn)
    if (const auto literal = exactScnLiteral(q, id); literal && (!literal->positive || !literal->integral))
      report(root.origin, "Oracle flashback SCN literals must be positive integers");
}
} // namespace
void validateOracleFlashback(Compilation &c) {
  for (const auto &q : c.model.queries)
    for (const auto &table : q.tables) {
      if (!table.oracleFlashback) continue;
      checkStop(c);
      const auto &flashback = *table.oracleFlashback;
      if (!q.rowLocks.empty())
        c.report(DiagnosticCode::InvalidQueryShape, flashback.origin,
                 "Oracle flashback row sources cannot be locked with FOR UPDATE");
      if (flashback.asOf)
        validateBound(c, q, flashback.asOf->value, flashback.asOf->unit, true);
      if (flashback.versions) {
        const auto &range = *flashback.versions;
        validateBound(c, q, range.lower, range.unit, false);
        validateBound(c, q, range.upper, range.unit, false);
        if (table.definition &&
            ((!table.query && table.definition->kind == ObjectKind::View) || table.definition->sessionTemporary))
          c.report(DiagnosticCode::InvalidQueryShape, range.origin,
                   "Oracle VERSIONS BETWEEN is unavailable for views and temporary tables");
        if (range.unit == OracleFlashbackUnit::Scn && range.lower && range.upper) {
          const auto lower = exactScnLiteral(q, range.lower);
          const auto upper = exactScnLiteral(q, range.upper);
          if (lower && upper && lower->integer && upper->integer && *lower->integer > *upper->integer)
            c.report(DiagnosticCode::InvalidQueryShape, range.origin, "flashback lower SCN exceeds the upper SCN");
        }
      }
    }
}
} // namespace quesail::sql::compiler
