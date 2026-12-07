#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {

std::vector<BasicTrinoProperty<NamePart>> TrinoParser::trinoProperties(bool parenthesized) {
  if (parenthesized) expect("(");
  std::vector<BasicTrinoProperty<NamePart>> entries;
  std::unordered_set<std::string> names;
  do {
    syntaxNode();
    if (entries.size() >= context_.options.limits.columnsPerQuery)
      fail("Trino property list exceeds the resource limit", DiagnosticCode::ResourceLimit);
    BasicTrinoProperty<NamePart> property;
    property.origin.begin = current().range.begin;
    property.name = namePart();
    if (!names.insert(asciiUpper(context_.ast.identifier(property.name.identifier))).second)
      fail("duplicate Trino connector property", DiagnosticCode::DuplicateAlias);
    expect("=");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"DEFAULT", "TRUE", "FALSE", "ARRAY"};
    if (!eat("DEFAULT")) {
      property.value = expression();
      requireScalar(property.value);
    }
    property.origin.end = previous().range.end;
    entries.push_back(std::move(property));
  } while (eat(","));
  if (parenthesized) expect(")");
  return entries;
}

bool TrinoParser::createDialectDdl(Statement &s, DdlSyntax &ddl) {
  using Object = ObjectKind;
  if (ddl.object != Object::Table && ddl.object != Object::Schema && ddl.object != Object::View &&
      ddl.object != Object::MaterializedView)
    return false;
  if (ddl.name.size() > (ddl.object == Object::Schema ? 2 : 3))
    fail("too many qualifiers in the Trino object name", DiagnosticCode::InvalidQueryShape);
  if (ddl.temporary || ddl.unlogged || ddl.unique || (ddl.ifNotExists && ddl.orReplace))
    fail("incompatible modifiers in the Trino object definition", DiagnosticCode::InvalidQueryShape);
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywordPunctuation = true;
      nameCompletionProbe_->keywords.assign(words.begin(), words.end());
    }
  };
  const auto feature = [&](SqlFeature value) {
    return featureStatus(context_.dialect, context_.options, value) == FeatureStatus::Available;
  };
  const auto comment = [&]() -> std::optional<std::string> {
    if (!eat("COMMENT")) return std::nullopt;
    if (current().kind != TokenKind::String) fail("Trino COMMENT requires a string literal");
    return take().value;
  };
  auto native = std::make_shared<BasicTrinoDdl<NamePart, QualifiedName>>();
  if (ddl.object == Object::Schema) {
    if (ddl.orReplace) fail("Trino CREATE SCHEMA does not support OR REPLACE");
    offer({"AUTHORIZATION", "WITH ("});
    if (eat("AUTHORIZATION")) {
      offer({"USER", "ROLE"});
      auto &principal = native->authorization.emplace();
      if (eat("USER")) principal.kind = TrinoPrincipalKind::User;
      else if (eat("ROLE")) principal.kind = TrinoPrincipalKind::Role;
      principal.name = namePart();
    }
    offer({"WITH ("});
    if (eat("WITH")) native->properties = trinoProperties(true);
  } else if (ddl.object == Object::MaterializedView) {
    const bool gracePeriod = feature(SqlFeature::TrinoMaterializedViewGracePeriod);
    const bool whenStale = feature(SqlFeature::TrinoMaterializedViewStaleness);
    offer({"COMMENT", "WITH (", "AS"});
    if (completionNameAhead()) {
      if (gracePeriod) nameCompletionProbe_->keywords.emplace_back("GRACE PERIOD");
      if (whenStale) nameCompletionProbe_->keywords.emplace_back("WHEN STALE");
    }
    if (eat("GRACE")) {
      if (!gracePeriod)
        fail("materialized view GRACE PERIOD requires Trino 411 or newer", DiagnosticCode::UnsupportedVersion);
      expect("PERIOD");
      offer({"INTERVAL"});
      if (!at("INTERVAL")) fail("GRACE PERIOD requires an INTERVAL literal");
      native->gracePeriod = intervalExpression();
      const auto &period = context_.ast.expression(native->gracePeriod);
      if (period.interval->leading < IntervalField::Day || (!period.value.empty() && period.value.front() == '-'))
        fail("GRACE PERIOD requires a non-negative day-time interval", DiagnosticCode::InvalidQueryShape);
      offer({"WHEN STALE", "COMMENT", "WITH (", "AS"});
    }
    if (eat("WHEN")) {
      if (!whenStale)
        fail("materialized view WHEN STALE requires Trino 479 or newer", DiagnosticCode::UnsupportedVersion);
      expect("STALE");
      offer({"INLINE", "FAIL"});
      if (eat("INLINE")) native->whenStale = TrinoStaleViewAction::Inline;
      else {
        expect("FAIL");
        native->whenStale = TrinoStaleViewAction::Fail;
      }
      offer({"COMMENT", "WITH (", "AS"});
    }
    ddl.tableComment = comment();
    if (ddl.tableComment) offer({"WITH (", "AS"});
    if (eat("WITH")) native->properties = trinoProperties(true);
    expect("AS");
    offer({"SELECT", "WITH", "TABLE", "VALUES"});
    s.source = storeQuery(select(false, true));
  } else if (ddl.object == Object::View) {
    if (ddl.ifNotExists && !feature(SqlFeature::TrinoViewExistenceGuard))
      fail("CREATE VIEW IF NOT EXISTS requires Trino 484 or newer", DiagnosticCode::UnsupportedVersion);
    offer({"COMMENT", "SECURITY DEFINER", "SECURITY INVOKER", "AS"});
    ddl.tableComment = comment();
    offer({"SECURITY DEFINER", "SECURITY INVOKER", "AS"});
    if (eat("SECURITY")) {
      offer({"DEFINER", "INVOKER"});
      if (eat("INVOKER")) native->viewSecurity = TrinoViewSecurity::Invoker;
      else {
        expect("DEFINER");
        native->viewSecurity = TrinoViewSecurity::Definer;
      }
    }
    expect("AS");
    offer({"SELECT", "WITH", "TABLE", "VALUES"});
    s.source = storeQuery(select(false, true));
  } else {
    if (ddl.orReplace && !feature(SqlFeature::TrinoReplaceTable))
      fail("CREATE OR REPLACE TABLE requires Trino 431 or newer", DiagnosticCode::UnsupportedVersion);
    bool declarationList = false;
    if (at("(") && (at(",", 2) || at(")", 2)) && !at("LIKE", 1)) {
      columnList(ddl.columns);
    } else if (eat("(")) {
      declarationList = true;
      bool including = false;
      do {
        syntaxNode();
        if (ddl.definitions.size() + native->likes.size() >= context_.options.limits.columnsPerQuery)
          fail("Trino table definition list exceeds the resource limit", DiagnosticCode::ResourceLimit);
        const auto origin = current().range.begin;
        offer({"LIKE"});
        if (eat("LIKE")) {
          auto &like = native->likes.emplace_back();
          like.beforeColumn = ddl.definitions.size();
          like.table = referencedName(NameCompletionKind::Relation);
          if (like.table.size() > 3)
            fail("Trino LIKE accepts a table in catalog.schema.table form", DiagnosticCode::InvalidQueryShape);
          offer({"INCLUDING PROPERTIES", "EXCLUDING PROPERTIES"});
          if (at("INCLUDING") || at("EXCLUDING")) {
            like.including = eat("INCLUDING");
            if (!*like.including) expect("EXCLUDING");
            expect("PROPERTIES");
            if (*like.including && including)
              fail("INCLUDING PROPERTIES can be used for at most one source", DiagnosticCode::InvalidQueryShape);
            including |= *like.including;
          }
          like.origin = {origin, previous().range.end};
        } else {
          auto &column = ddl.definitions.emplace_back();
          column.name = namePart();
          column.type = typeSpec();
          validateColumnType(column.type);
          const bool columnDefault = feature(SqlFeature::TrinoColumnDefault);
          offer({"NOT NULL", "COMMENT", "WITH ("});
          if (columnDefault && completionNameAhead()) nameCompletionProbe_->keywords.push_back("DEFAULT");
          if (eat("DEFAULT")) {
            if (!columnDefault)
              fail("Trino column DEFAULT requires release 477 or newer", DiagnosticCode::UnsupportedVersion);
            column.defaultValue = expression(0, false, true);
            requireScalar(column.defaultValue);
          }
          if (eat("NOT")) {
            const auto begin = previous().range.begin;
            expect("NULL");
            column.nullable = false;
            column.nullabilityOrigin = {begin, previous().range.end};
          }
          column.comment = comment();
          if (eat("WITH")) native->columnProperties.emplace_back(ddl.definitions.size() - 1, trinoProperties(true));
          column.origin = {origin, previous().range.end};
        }
      } while (eat(","));
      expect(")");
    }
    offer({"COMMENT", "WITH (", "AS"});
    ddl.tableComment = comment();
    offer({"WITH (", "AS"});
    if (eat("WITH")) native->properties = trinoProperties(true);
    if (declarationList) {
      if (at("AS")) fail("Trino CREATE TABLE AS uses output aliases in place of typed columns");
    } else {
      expect("AS");
      offer({"SELECT", "WITH", "TABLE", "VALUES"});
      s.source = storeQuery(select(false, true));
      offer({"WITH DATA", "WITH NO DATA"});
      if (eat("WITH")) {
        ddl.withNoData = eat("NO");
        expect("DATA");
        native->withData = !ddl.withNoData;
      }
    }
  }
  const bool inlineColumns = std::any_of(ddl.definitions.begin(), ddl.definitions.end(),
      [](const auto &column) { return column.comment || column.defaultValue; });
  const bool nativeOptions = ddl.tableComment || inlineColumns || !ddl.columns.empty() ||
      !native->properties.empty() || !native->likes.empty() ||
      !native->columnProperties.empty() || native->viewSecurity || native->authorization || native->withData ||
      (ddl.object == Object::Table && ddl.orReplace) || ddl.object == Object::MaterializedView;
  if (nativeOptions) ddl.trino = std::move(native);
  return true;
}

bool TrinoParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::MaterializedView) {
    if (ddl.name.size() > 3) fail("too many qualifiers in the Trino materialized view name");
    if (completionNameAhead()) {
      if (featureStatus(context_.dialect, context_.options, SqlFeature::TrinoRenameMaterializedView) == FeatureStatus::Available)
        nameCompletionProbe_->keywords.emplace_back("RENAME TO");
      if (!ddl.ifExists && featureStatus(context_.dialect, context_.options,
                                        SqlFeature::TrinoMaterializedViewProperties) == FeatureStatus::Available)
        nameCompletionProbe_->keywords.emplace_back("SET PROPERTIES");
    }
    if (eat("RENAME")) {
      if (featureStatus(context_.dialect, context_.options, SqlFeature::TrinoRenameMaterializedView) != FeatureStatus::Available)
        fail("materialized view RENAME requires Trino 364 or newer", DiagnosticCode::UnsupportedVersion);
      expect("TO");
      auto target = qualifiedName();
      if (target.size() > 3) fail("too many qualifiers in the Trino materialized view name");
      ddl.renames.emplace_back(ddl.name, std::move(target));
    } else {
      expect("SET");
      expect("PROPERTIES");
      if (ddl.ifExists) fail("Trino uses IF EXISTS only with materialized view RENAME");
      if (featureStatus(context_.dialect, context_.options, SqlFeature::TrinoMaterializedViewProperties) != FeatureStatus::Available)
        fail("materialized view SET PROPERTIES requires Trino 369 or newer", DiagnosticCode::UnsupportedVersion);
      auto native = std::make_shared<BasicTrinoDdl<NamePart, QualifiedName>>();
      native->properties = trinoProperties(false);
      ddl.trino = std::move(native);
    }
    return true;
  }
  if (ddl.object != ObjectKind::Table || !at("SET") || !at("PROPERTIES", 1))
    return false;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::TrinoSetTableProperties) != FeatureStatus::Available)
    fail("ALTER TABLE SET PROPERTIES requires Trino 364 or newer", DiagnosticCode::UnsupportedVersion);
  if (ddl.name.size() > 3)
    fail("too many qualifiers in the Trino table name", DiagnosticCode::InvalidQueryShape);
  expect("SET");
  expect("PROPERTIES");
  auto native = std::make_shared<BasicTrinoDdl<NamePart, QualifiedName>>();
  native->properties = trinoProperties(false);
  ddl.trino = std::move(native);
  return true;
}

Statement TrinoParser::refreshMaterializedView() {
  Statement statement;
  statement.kind = StatementKind::RefreshMaterializedView;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::MaterializedView;
  expect("REFRESH");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"MATERIALIZED VIEW"};
  expect("MATERIALIZED");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"VIEW"};
  expect("VIEW");
  ddl.name = referencedName(NameCompletionKind::MaterializedView);
  if (ddl.name.size() > 3) fail("too many qualifiers in the Trino materialized view name");
  if (at("WITH")) fail("Trino REFRESH MATERIALIZED VIEW does not take a data clause");
  return statement;
}

} // namespace quesail::sql::compiler
