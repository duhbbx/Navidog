#include "frontends.hpp"
#include <algorithm>
#include <array>
#include <charconv>

namespace quesail::sql::compiler {
namespace {
std::optional<std::int64_t> integerLiteral(const ModelStatement &query, const ModelExpression &expression) {
  const auto &value = expression.kind == ExprKind::Unary && expression.operands.size() == 1
      ? query.expressions.at(expression.operands.front()) : expression;
  if (value.kind != ExprKind::Number) return {};
  std::string spelling;
  if (expression.kind == ExprKind::Unary && expression.value == "-") spelling.push_back('-');
  spelling += value.value;
  std::int64_t result = 0;
  const auto parsed = std::from_chars(spelling.data(), spelling.data() + spelling.size(), result);
  return parsed.ec == std::errc{} && parsed.ptr == spelling.data() + spelling.size()
      ? std::optional<std::int64_t>{result} : std::nullopt;
}

constexpr std::array<const char *, 13> projectionEncodings{
    "AUTO", "BLOCKDICT_COMP", "BLOCK_DICT", "BZIP_COMP", "COMMONDELTA_COMP", "DELTARANGE_COMP",
    "DELTAVAL", "GCDDELTA", "GZIP_COMP", "RLE", "ZSTD_COMP", "ZSTD_FAST_COMP", "ZSTD_HIGH_COMP"};
}

void VerticaParser::projectionKeywords(std::initializer_list<const char *> words) {
  if (completionNameAhead())
    nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
}

bool VerticaParser::customAliasBoundary() const {
  return projectionQuery_ && (at("SEGMENTED") || at("UNSEGMENTED") || at("KSAFE") ||
                              (at("ON") && at("PARTITION", 1)));
}

BasicVerticaProjection<NamePart>::Column VerticaParser::projectionColumn(std::size_t group) {
  BasicVerticaProjection<NamePart>::Column column;
  column.name = namePart();
  column.storageGroup = group;
  column.origin.begin = column.name.range.begin;
  projectionKeywords({"ENCODING", "ACCESSRANK"});
  if (eat("ENCODING")) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.assign(projectionEncodings.begin(), projectionEncodings.end());
    const auto found = std::find_if(projectionEncodings.begin(), projectionEncodings.end(),
                                   [&](const auto *encoding) { return at(encoding); });
    if (found == projectionEncodings.end())
      fail("unknown Vertica projection column encoding", DiagnosticCode::InvalidQueryShape);
    column.encoding = *found;
    take();
  }
  projectionKeywords({"ACCESSRANK"});
  if (eat("ACCESSRANK")) column.accessRank = ddlUnsignedInteger();
  column.origin.end = previous().range.end;
  return column;
}

void VerticaParser::projectionRange(BasicVerticaProjection<NamePart> &projection, bool includeOn) {
  if (includeOn) expect("ON");
  expect("PARTITION");
  expect("RANGE");
  if (!includeOn) return;
  expect("BETWEEN");
  projection.lower = expression(precedence("AND") + 1);
  requireScalar(projection.lower);
  expect("AND");
  projection.upper = expression();
  requireScalar(projection.upper);
}

std::optional<Statement> VerticaParser::dialectStatement() {
  using Action = VerticaProjectionAction;
  using Kind = VerticaProjectionKind;
  if (!(at("CREATE") || at("ALTER") || at("DROP"))) return {};
  if (windowProbeHere(1)) nameCompletionProbe_->keywords.emplace_back("PROJECTION");
  if (!at("PROJECTION", 1)) return {};
  const auto operation = take();
  const auto verb = asciiUpper(operation.value);
  expect("PROJECTION");
  Statement statement;
  auto *ddl = &statement.ddl.emplace();
  auto projection = std::make_shared<BasicVerticaProjection<NamePart>>();
  ddl->object = ObjectKind::Projection;
  ddl->verticaProjection = projection;
  projection->origin.begin = operation.range.begin;
  const auto readName = [&](bool existing) {
    auto name = qualifiedName(false, existing ? NameCompletionKind::VerticaProjection : NameCompletionKind::None);
    if (name.size() > 3) fail("Vertica permits at most database, schema and projection name");
    return name;
  };
  if (verb == "DROP") {
    statement.kind = StatementKind::Drop;
    projection->action = Action::Drop;
    projectionKeywords({"IF EXISTS"});
    ifExists(*ddl);
    do {
      syntaxNode();
      ddl->names.push_back(readName(true));
    } while (eat(","));
    ddl->name = ddl->names.front();
    projectionKeywords({"RESTRICT", "CASCADE"});
    if (eat("CASCADE")) ddl->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) ddl->dropBehavior = DropBehavior::Restrict;
  } else if (verb == "ALTER") {
    statement.kind = StatementKind::Alter;
    ddl->name = readName(true);
    projectionKeywords({"RENAME TO", "ON PARTITION RANGE BETWEEN", "REMOVE PARTITION RANGE", "ENABLE", "DISABLE"});
    if (eat("RENAME")) {
      projection->action = Action::Rename;
      expect("TO");
      projection->rename = namePart();
    } else if (eat("ENABLE")) projection->action = Action::Enable;
    else if (eat("DISABLE")) projection->action = Action::Disable;
    else if (eat("REMOVE")) {
      projection->action = Action::RemoveRange;
      projectionRange(*projection, false);
    } else {
      projection->action = Action::SetRange;
      projectionRange(*projection, true);
    }
  } else {
    statement.kind = StatementKind::Create;
    projectionKeywords({"IF NOT EXISTS"});
    ifNotExists(*ddl);
    ddl->name = readName(false);
    projectionKeywords({"AS SELECT", "("});
    if (eat("(")) {
      std::size_t group = 0;
      const auto add = [&](std::size_t storageGroup) {
        syntaxNode();
        if (projection->columns.size() >= context_.options.limits.columnsPerQuery)
          fail("Vertica projection column limit exceeded", DiagnosticCode::ResourceLimit);
        projection->columns.push_back(projectionColumn(storageGroup));
      };
      do {
        if (at("GROUPED") && at("(", 1)) {
          take();
          expect("(");
          ++group;
          add(group);
          expect(",");
          do add(group); while (eat(","));
          expect(")");
        } else add(0);
      } while (eat(","));
      expect(")");
    }
    expect("AS");
    projectionKeywords({"SELECT"});
    if (!at("SELECT") && !at("(")) fail("Vertica projection requires an AS SELECT query");
    struct AliasScope {
      bool &active;
      explicit AliasScope(bool &value) : active(value) { active = true; }
      ~AliasScope() { active = false; }
    } aliasScope(projectionQuery_);
    auto query = select(false, true);
    if (query.setOperation || query.tables.size() != 1 || query.tables.front().name.empty() ||
        query.valuesQuery || query.distinct || !query.ctes.empty() || query.where || query.having ||
        query.qualify || !query.namedWindows.empty() || query.limit.count || query.limit.offset) {
      context_.report(DiagnosticCode::InvalidQueryShape, query.range,
                       "Vertica projection requires one anchor table and a supported SELECT shape");
      throw ParseFailure{};
    }
    for (const auto &item : query.projections) {
      const auto &value = context_.ast.expression(item.expression);
      if (value.kind == ExprKind::Call && value.name.size() == 1 &&
          asciiUpper(context_.ast.identifier(value.name.front().identifier)) == "MATCH_COLUMNS") {
        context_.report(DiagnosticCode::UnsupportedSyntax, value.range,
                         "Vertica MATCH_COLUMNS projection expansion requires native pattern matching");
        throw ParseFailure{};
      }
    }
    if (query.limitBy) {
      projection->kind = Kind::TopK;
      const auto &count = context_.ast.expression(query.limitBy->count);
      if (count.kind != ExprKind::Number || count.value.find_first_not_of("0123456789") != std::string::npos ||
          count.value.find_first_not_of('0') == std::string::npos || !query.groupBy.empty() || !query.orderBy.empty())
        fail("Vertica Top-K projection requires a positive constant LIMIT OVER without other sort and group clauses",
             DiagnosticCode::InvalidQueryShape);
    } else if (!query.groupBy.empty() || query.groupByAll || !query.groupingSets.empty()) {
      projection->kind = Kind::LiveAggregate;
      if (query.groupByAll || !query.groupingSets.empty() || !query.orderBy.empty())
        fail("Vertica live aggregate projection requires a simple GROUP BY", DiagnosticCode::InvalidQueryShape);
    }
    if (projection->kind == Kind::Standard) {
      projectionKeywords({"SEGMENTED BY", "UNSEGMENTED ALL NODES"});
      if (eat("SEGMENTED")) {
        projection->segmentation = VerticaSegmentation::Hash;
        expect("BY");
        query.verticaProjectionSegmentation = expression();
        requireScalar(query.verticaProjectionSegmentation);
        expect("ALL");
        expect("NODES");
        if (eat("OFFSET")) projection->offset = ddlUnsignedInteger();
      } else if (eat("UNSEGMENTED")) {
        projection->segmentation = VerticaSegmentation::Unsegmented;
        expect("ALL");
        expect("NODES");
      }
    }
    projectionKeywords({"KSAFE"});
    if (eat("KSAFE")) {
      projection->ksafeWritten = true;
      if (current().kind == TokenKind::Number) projection->ksafe = ddlUnsignedInteger();
    }
    if (projection->kind == Kind::Standard) {
      projectionKeywords({"ON PARTITION RANGE BETWEEN"});
      if (at("ON")) projectionRange(*projection, true);
    }
    statement.source = storeQuery(std::move(query));
  }
  projection->origin.end = previous().range.end;
  return statement;
}
void validateVerticaProjectionSemantics(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.verticaProjectionSegmentation) {
      const auto &expression = query.expressions.at(query.verticaProjectionSegmentation);
      const auto &type = c.model.types.get(expression.sqlType);
      const auto number = integerLiteral(query, expression);
      if (type.arrayDimensions || (number && *number < 0) ||
          (type.family != TypeFamily::Unknown && type.family != TypeFamily::Integer))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Vertica segmentation must produce nonnegative INTEGER values");
    }
    if (!query.ddl || !query.ddl->verticaProjection) continue;
    const auto &projection = *query.ddl->verticaProjection;
    if (!projection.lower) continue;
    std::vector<ExprId> work{projection.lower, projection.upper};
    std::vector<bool> checked(query.expressions.size());
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      if (!id || checked[id]) continue;
      checked[id] = true;
      const auto &bound = query.expressions.at(id);
      if (bound.kind == ExprKind::Parameter || bound.query || bound.window ||
          bound.routineVolatility == FunctionVolatility::Volatile) {
        c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                 "Vertica projection partition range bounds require literals or stable expressions");
      } else work.insert(work.end(), bound.operands.begin(), bound.operands.end());
    }
    const auto &lower = query.expressions.at(projection.lower);
    const auto &upper = query.expressions.at(projection.upper);
    const auto lowerInteger = integerLiteral(query, lower), upperInteger = integerLiteral(query, upper);
    if (lowerInteger && upperInteger && *upperInteger < *lowerInteger)
      c.report(DiagnosticCode::InvalidQueryShape, upper.origin,
               "Vertica projection partition range upper bound precedes the lower bound");
  }
}
} // namespace quesail::sql::compiler
