#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
namespace {
bool validJobInterval(std::string_view value) {
  if (value == "0") return true;
  while (!value.empty()) {
    std::size_t digits = 0, dots = 0, i = 0;
    for (; i < value.size(); ++i) {
      if (value[i] >= '0' && value[i] <= '9') ++digits;
      else if (value[i] == '.') ++dots;
      else break;
    }
    if (!digits || dots > 1 || i == value.size() ||
        (value[i] != 'd' && value[i] != 'h' && value[i] != 'm'))
      return false;
    value.remove_prefix(i + 1);
  }
  return true;
}
} // namespace

bool Parser::tiDbTtlOption(DdlSyntax &ddl, bool alter) {
  const bool remove = alter && at("REMOVE") && at("TTL", 1);
  const bool rule = at("TTL"), enabled = at("TTL_ENABLE"), interval = at("TTL_JOB_INTERVAL");
  if (!remove && !rule && !enabled && !interval) return false;
  const auto dialect = context_.dialect;
  const auto status = featureStatus(dialect, context_.options,
      interval ? SqlFeature::TiDbTtlJobInterval : SqlFeature::TiDbTtl);
  if (status == FeatureStatus::Unavailable)
    fail("TTL table options require native TiDB syntax", DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail(interval ? "TTL_JOB_INTERVAL requires TiDB 6.6 or later" : "table TTL requires TiDB 6.5 or later",
         DiagnosticCode::UnsupportedVersion);
  syntaxNode();
  auto ttl = ddl.tiDbTtl ? std::make_shared<BasicTiDbTtl<NamePart>>(*ddl.tiDbTtl)
                        : std::make_shared<BasicTiDbTtl<NamePart>>();
  const auto start = take().range.begin;
  if (!ddl.tiDbTtl) ttl->origin.begin = start;
  if (ttl->remove || (remove && ddl.tiDbTtl))
    fail("REMOVE TTL must be an independent ALTER TABLE action");
  const auto keywords = [&](std::initializer_list<std::string> choices) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.assign(choices);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  if (remove) {
    expect("TTL");
    ttl->remove = true;
  } else {
    eat("=");
    if (rule) {
      if (completionNameAhead()) {
        noteTableColumn(ddl.name);
        auto &candidates = nameCompletionProbe_->tiDbTtlColumns.emplace();
        for (const auto &column : ddl.definitions) {
          checkStop(context_);
          const auto type = lowerTypeSpec(context_, column.type);
          const auto resolved = resolveDeclaredType(type, dialect).type;
          if (possibleTiDbTtlColumn(typeCategory(type.name, dialect), &resolved))
            candidates.push_back(canonicalIdentifier(dialect,
                context_.ast.identifier(column.name.identifier), column.name.quoted));
        }
      }
      const auto column = namePart();
      keywords({"+ INTERVAL"});
      expect("+");
      keywords({"INTERVAL"});
      expect("INTERVAL");
      const auto &previous = current();
      const auto kind = previous.kind;
      const bool introducer = kind == TokenKind::Word && !previous.value.empty() &&
          ((previous.value.front() == '_' && !mySqlLiteralCharacterSet(previous.value).empty()) || at("N"));
      if (kind != TokenKind::Number && kind != TokenKind::String && kind != TokenKind::BinaryLiteral &&
          !introducer && !at("TRUE") && !at("FALSE") && !at("NULL")) {
        keywords({"0", "1", "7", "30"});
        fail("TTL INTERVAL requires a literal amount");
      }
      const auto amount = primary();
      const auto &literal = context_.ast.expression(amount);
      if (literal.kind != ExprKind::Number && literal.kind != ExprKind::String &&
          literal.kind != ExprKind::BinaryLiteral && literal.kind != ExprKind::Boolean && literal.kind != ExprKind::Null)
        fail("TTL INTERVAL requires a literal amount");
      if (completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        for (int i = 1; i <= static_cast<int>(IntervalUnit::SecondMicrosecond); ++i)
          choices.emplace_back(intervalUnitName(static_cast<IntervalUnit>(i)));
        nameCompletionProbe_->keywordPunctuation = true;
      }
      ttl->rule = BasicTiDbTtl<NamePart>::Rule{column, column.range, amount, mySqlIntervalUnit()};
    } else {
      if (enabled) keywords({"'ON'", "'OFF'"});
      else keywords({"'30m'", "'1h'", "'1d'"});
      if (current().kind != TokenKind::String)
        fail(enabled ? "TTL_ENABLE requires 'ON' or 'OFF'" : "TTL_JOB_INTERVAL requires a quoted duration");
      auto value = take();
      if (enabled) {
        const auto spelling = asciiUpper(value.value);
        if (spelling != "ON" && spelling != "OFF") {
          context_.report(DiagnosticCode::ExpectedToken, value.range, "TTL_ENABLE requires 'ON' or 'OFF'");
          throw ParseFailure{};
        }
        ttl->enabled = spelling == "ON";
      } else {
        if (!validJobInterval(value.value)) {
          context_.report(DiagnosticCode::ExpectedToken, value.range,
                          "TTL_JOB_INTERVAL requires a duration using days, hours or minutes");
          throw ParseFailure{};
        }
        ttl->jobInterval = node({ExprKind::String, value.range, std::move(value.value), {}, {}});
      }
    }
  }
  ttl->origin.end = previous().range.end;
  ddl.tiDbTtl = std::move(ttl);
  return true;
}

void Parser::noteTiDbTtlOptions(const DdlSyntax &ddl) {
  if (!ddl.tiDbTtl || !completionNameAhead()) return;
  const auto &ttl = *ddl.tiDbTtl;
  auto &choices = nameCompletionProbe_->keywords;
  if (!ttl.rule) choices.emplace_back("TTL");
  if (!ttl.enabled) choices.emplace_back("TTL_ENABLE");
  if (!ttl.jobInterval &&
      featureStatus(context_.dialect, context_.options, SqlFeature::TiDbTtlJobInterval) == FeatureStatus::Available)
    choices.emplace_back("TTL_JOB_INTERVAL");
  nameCompletionProbe_->keywordPunctuation = !choices.empty();
}

bool possibleTiDbTtlColumn(ValueType category, const SqlType *type) {
  if (type && type->family != TypeFamily::Unknown)
    return type->family == TypeFamily::Date || type->family == TypeFamily::Timestamp;
  return category == ValueType::Unknown;
}

std::optional<Diagnostic> applyTiDbTtl(TableDefinition &table, const BasicTiDbTtl<std::string> &ttl) {
  if (table.sessionTemporary)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, ttl.origin, "TiDB temporary tables cannot have TTL"};
  if (ttl.remove) {
    table.tiDbTtlColumn = std::string{};
    return {};
  }
  if (ttl.rule) {
    const auto &rule = *ttl.rule;
    const auto name = asciiUpper(rule.column);
    const auto field = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &column) {
      return asciiUpper(column.name) == name;
    });
    if (field == table.columns.end()) {
      if (table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, rule.columnOrigin, "TTL column does not exist: " + rule.column};
    } else if (!possibleTiDbTtlColumn(field->type, field->sqlType.get())) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, rule.columnOrigin,
                        "TiDB TTL requires a DATE, DATETIME or TIMESTAMP column"};
    }
    table.tiDbTtlColumn = rule.column;
  } else if (table.tiDbTtlColumn && table.tiDbTtlColumn->empty()) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, ttl.origin,
                      "TTL_ENABLE and TTL_JOB_INTERVAL require a TTL rule on the table"};
  }
  return {};
}

void validateTiDbTtlAmount(Compilation &compilation, const ModelStatement &statement) {
  if (!statement.ddl || !statement.ddl->tiDbTtl || !statement.ddl->tiDbTtl->rule) return;
  const auto &value = statement.expressions.at(statement.ddl->tiDbTtl->rule->amount);
  if (value.kind == ExprKind::Null) {
    compilation.report(DiagnosticCode::InvalidQueryShape, value.origin, "TTL INTERVAL cannot use a NULL amount");
  } else if (value.kind == ExprKind::String && statement.ddl->tiDbTtl->rule->unit <= IntervalUnit::Microsecond &&
             value.value.find_first_of("0123456789") == std::string::npos) {
    compilation.report(DiagnosticCode::InvalidQueryShape, value.origin, "TTL INTERVAL requires a numeric amount for this unit");
  }
}
} // namespace navidog::sql::compiler
