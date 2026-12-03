#include "postgres_publication.hpp"
#include "frontends/frontends.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace navidog::sql::compiler {
namespace {
using Action = PgPublicationAction;
using MemberKind = PgPublicationMemberKind;
using Operations = PgPublicationOperations;
constexpr std::array operationWords{
    std::pair{"insert", &Operations::insert}, std::pair{"update", &Operations::update},
    std::pair{"delete", &Operations::remove}, std::pair{"truncate", &Operations::truncate}};

bool booleanText(std::string_view text) {
  constexpr auto whitespace = " \t\r\n\v\f";
  const auto begin = text.find_first_not_of(whitespace);
  if (begin == text.npos) return false;
  const auto value = asciiUpper(text.substr(begin, text.find_last_not_of(whitespace) - begin + 1));
  if (value == "0" || value == "1" || value == "ON" || value == "OF" || value == "OFF") return true;
  for (const std::string_view word : {"TRUE", "FALSE", "YES", "NO"})
    if (word.substr(0, value.size()) == value) return true;
  return false;
}

std::optional<Operations> parseOperations(std::string_view text) {
  constexpr auto whitespace = " \t\r\n\v\f";
  Operations operations;
  auto begin = text.find_first_not_of(whitespace);
  if (begin == text.npos) return operations;
  for (;;) {
    std::string item;
    if (text[begin] == '"') {
      ++begin;
      const auto end = text.find('"', begin);
      if (end == text.npos) return {};
      item = std::string(text.substr(begin, end - begin));
      begin = text.find_first_not_of(whitespace, end + 1);
    } else {
      const auto end = text.find_first_of(" ,\t\r\n\v\f", begin);
      item = asciiUpper(text.substr(begin, end - begin));
      for (auto &letter : item)
        if (letter >= 'A' && letter <= 'Z') letter += 'a' - 'A';
      begin = end == text.npos ? end : text.find_first_not_of(whitespace, end);
    }
    const auto operation = std::find_if(operationWords.begin(), operationWords.end(),
        [&](const auto &candidate) { return item == candidate.first; });
    if (operation == operationWords.end()) return {};
    operations.*(operation->second) = true;
    if (begin == text.npos) return operations;
    if (text[begin] != ',') return {};
    begin = text.find_first_not_of(whitespace, begin + 1);
    if (begin == text.npos) return {};
  }
}

void validateFilter(Compilation &c, const ModelStatement &scope) {
  if (!scope.where || scope.where >= scope.expressions.size()) return;
  const auto &predicate = scope.expressions.at(scope.where);
  if (predicate.type != ValueType::Unknown && predicate.type != ValueType::Null &&
      predicate.type != ValueType::Boolean && predicate.kind != ExprKind::String)
    c.report(DiagnosticCode::InvalidQueryShape, predicate.origin,
             "a PostgreSQL publication WHERE condition must return a Boolean");
  if (predicate.kind == ExprKind::String && !booleanText(predicate.value))
    c.report(DiagnosticCode::InvalidQueryShape, predicate.origin, "invalid Boolean literal in a publication row filter");
  constexpr std::array<std::string_view, 6> systemColumns{"tableoid", "ctid", "xmin", "xmax", "cmin", "cmax"};
  const auto notSystemName = [](const auto &name) {
    return name.size() > 1 && name[name.size() - 2] != "pg_catalog";
  };
  for (const auto &expression : scope.expressions) {
    checkStop(c);
    const bool systemColumn = expression.kind == ExprKind::Name && !expression.name.empty() &&
        std::find(systemColumns.begin(), systemColumns.end(), expression.name.back()) != systemColumns.end();
    if (expression.query || expression.kind == ExprKind::Parameter || expression.kind == ExprKind::Window ||
        expression.kind == ExprKind::AggregateFilter || expression.kind == ExprKind::Star || expression.kind == ExprKind::Subscript ||
        expression.rowBinding || systemColumn || (expression.kind == ExprKind::Collate && notSystemName(expression.name)) ||
        (expression.castType && notSystemName(expression.castType->name))) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "this expression is unavailable in a PostgreSQL publication row filter");
      continue;
    }
    if (expression.kind == ExprKind::Call) {
      const auto kind = callKind(expression, c.dialect);
      const auto volatility = callVolatility(expression, c.dialect);
      if (notSystemName(expression.name) ||
          (expression.routineResolved && !expression.routineSchema.empty() && expression.routineSchema != "pg_catalog") ||
          (kind != RoutineKind::Unknown && kind != RoutineKind::Scalar) ||
          volatility == FunctionVolatility::Stable || volatility == FunctionVolatility::Volatile)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "publication row filters allow only immutable built-in scalar functions");
    }
  }
}
} // namespace

std::string_view pgPublicationActionName(PgPublicationAction action) {
  switch (action) {
  case Action::Create: return "CREATE";
  case Action::Add: return "ADD";
  case Action::SetMembers: case Action::SetOptions: return "SET";
  case Action::Remove: case Action::Drop: return "DROP";
  case Action::Owner: return "OWNER TO";
  case Action::Rename: return "RENAME TO";
  }
  return {};
}

std::string pgPublicationOperationsText(const PgPublicationOperations &operations) {
  std::string result;
  for (const auto &[name, active] : operationWords)
    if (operations.*active) {
      if (!result.empty()) result += ", ";
      result += name;
    }
  return result;
}

Statement Parser::postgresPublicationStatement() {
  fail("publication DDL requires the native PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
}

Statement PostgreSQLParser::postgresPublicationStatement() {
  const auto begin = current().range.begin;
  if (!context_.options.postgresAtLeast(10))
    fail("logical replication publications require PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  Statement statement;
  statement.kind = StatementKind::PostgresPublication;
  auto publication = std::make_shared<PgPublicationSyntax>();
  statement.postgresPublication = publication;
  const bool create = eat("CREATE");
  const bool drop = !create && eat("DROP");
  if (!create && !drop) expect("ALTER");
  expect("PUBLICATION");
  if (drop && completionNameAhead()) nameCompletionProbe_->keywords = {"IF EXISTS"};
  if (drop && eat("IF")) {
    expect("EXISTS");
    publication->ifExists = true;
  }
  do {
    syntaxNode();
    if (!create && completionNameAhead()) nameCompletionProbe_->postgresReplicationObject = CatalogObjectKind::Publication;
    auto name = namePart();
    publication->nameOrigins.push_back(name.range);
    publication->names.push_back(name);
  } while (drop && eat(","));
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (create) {
    suggest({"FOR", "WITH"});
    if (eat("FOR")) {
      publicationMembers(*publication, true);
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("WITH");
    }
    if (eat("WITH")) publication->options = publicationOptions();
  } else if (drop) {
    publication->action = Action::Drop;
    suggest({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) publication->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) publication->dropBehavior = DropBehavior::Restrict;
  } else {
    suggest({"ADD", "DROP", "SET", "OWNER TO", "RENAME TO"});
    if (at("ADD") || at("DROP")) {
      const bool add = eat("ADD");
      if (!add) expect("DROP");
      publication->action = add ? Action::Add : Action::Remove;
      publicationMembers(*publication, false);
    } else if (eat("SET")) {
      if (at("(")) {
        publication->action = Action::SetOptions;
        publication->options = publicationOptions();
      } else {
        publication->action = Action::SetMembers;
        publicationMembers(*publication, context_.options.postgresAtLeast(19) || at("ALL"));
      }
    } else if (eat("OWNER")) {
      publication->action = Action::Owner;
      publication->owner = replicationOwner();
    } else if (eat("RENAME")) {
      publication->action = Action::Rename;
      expect("TO");
      publication->rename = namePart();
    } else fail("expected a PostgreSQL ALTER PUBLICATION operation");
  }
  publication->origin = {begin, previous().range.end};
  return statement;
}

BasicPgRoleReference<NamePart> PostgreSQLParser::replicationOwner() {
  expect("TO");
  BasicPgRoleReference<NamePart> owner;
  owner.origin.begin = current().range.begin;
  if (completionNameAhead()) {
    nameCompletionProbe_->postgresReplicationObject = CatalogObjectKind::Role;
    auto &words = nameCompletionProbe_->keywords;
    words = {"CURRENT_USER", "SESSION_USER"};
    if (context_.options.postgresAtLeast(14)) words.emplace_back("CURRENT_ROLE");
  }
  if (at("CURRENT_ROLE") && !context_.options.postgresAtLeast(14))
    fail("CURRENT_ROLE as the owner requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
  if (eat("CURRENT_ROLE")) owner.kind = PgRoleReferenceKind::CurrentRole;
  else if (eat("CURRENT_USER")) owner.kind = PgRoleReferenceKind::CurrentUser;
  else if (eat("SESSION_USER")) owner.kind = PgRoleReferenceKind::SessionUser;
  else owner.name = namePart();
  owner.origin.end = previous().range.end;
  return owner;
}

void PostgreSQLParser::publicationMembers(PgPublicationSyntax &publication, bool allowAll) {
  const auto suggest = [&](bool allOnly) {
    if (!completionNameAhead()) return;
    auto &words = nameCompletionProbe_->keywords;
    words.clear();
    if (!allOnly) {
      words.emplace_back("TABLE");
      if (context_.options.postgresAtLeast(15)) words.emplace_back("TABLES IN SCHEMA");
    }
    if (allowAll && !publication.allTables) words.emplace_back("ALL TABLES");
    if (allowAll && !publication.allSequences && context_.options.postgresAtLeast(19))
      words.emplace_back("ALL SEQUENCES");
  };
  suggest(false);
  if (at("ALL")) {
    if (!allowAll) fail("ADD and DROP use explicit publication tables or schemas");
    if (publication.action == Action::SetMembers && !context_.options.postgresAtLeast(19))
      fail("ALTER PUBLICATION SET ALL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    do {
      suggest(true);
      expect("ALL");
      if (completionNameAhead()) {
        auto &words = nameCompletionProbe_->keywords;
        words = {};
        if (!publication.allTables) words.push_back("TABLES");
        if (!publication.allSequences && context_.options.postgresAtLeast(19)) words.push_back("SEQUENCES");
      }
      if (eat("TABLES")) {
        if (publication.allTables) fail("publication ALL TABLES can appear only once");
        publication.allTables = true;
        if (completionNameAhead() && context_.options.postgresAtLeast(19)) nameCompletionProbe_->keywords = {"EXCEPT"};
        if (at("EXCEPT")) {
          if (!context_.options.postgresAtLeast(19))
            fail("publication table exclusions require PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
          take();
          expect("(");
          do {
            if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE"};
            expect("TABLE");
            publicationTableList(publication.exclusions, true, false);
          } while (eat(","));
          expect(")");
        }
      } else {
        expect("SEQUENCES");
        if (!context_.options.postgresAtLeast(19))
          fail("publication ALL SEQUENCES requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
        if (publication.allSequences) fail("publication ALL SEQUENCES can appear only once");
        publication.allSequences = true;
      }
    } while (eat(","));
    return;
  }
  do {
    suggest(false);
    if (eat("TABLE")) {
      publicationTableList(publication.members, false, publication.action == Action::Remove);
    } else if (at("TABLES")) {
      if (!context_.options.postgresAtLeast(15))
        fail("publication TABLES IN SCHEMA requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      take();
      expect("IN");
      expect("SCHEMA");
      for (;;) {
        syntaxNode();
        if (completionNameAhead()) {
          nameCompletionProbe_->postgresReplicationObject = CatalogObjectKind::Schema;
          nameCompletionProbe_->keywords = {"CURRENT_SCHEMA"};
        }
        auto &member = publication.members.emplace_back();
        const auto first = current().range.begin;
        if (eat("CURRENT_SCHEMA")) member.kind = MemberKind::CurrentSchema;
        else {
          member.kind = MemberKind::Schema;
          member.name.push_back(namePart());
        }
        member.origin = member.nameOrigin = {first, previous().range.end};
        if (!at(",") || at("TABLE", 1) || (at("TABLES", 1) && at("IN", 2))) break;
        take();
      }
    } else fail("expected TABLE or TABLES IN SCHEMA in the publication object list");
  } while (eat(","));
}

void PostgreSQLParser::publicationTableList(std::vector<PgPublicationSyntax::Member> &members, bool excluded, bool removing) {
  for (;;) {
    syntaxNode();
    auto &member = members.emplace_back();
    const auto begin = current().range.begin;
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ONLY"};
    const bool only = eat("ONLY");
    const bool grouped = only && eat("(");
    if (completionNameAhead()) nameCompletionProbe_->postgresReplicationObject = CatalogObjectKind::Table;
    member.name = qualifiedName();
    if (member.name.size() > 3) fail("too many PostgreSQL publication table qualifiers");
    member.nameOrigin = {member.name.front().range.begin, member.name.back().range.end};
    if (grouped) expect(")");
    if (only) member.inheritance = TableInheritance::Only;
    else if (eat("*")) member.inheritance = TableInheritance::IncludeDescendants;
    if (!excluded && at("(")) {
      if (!context_.options.postgresAtLeast(15))
        fail("publication column lists require PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      const auto opening = take().range;
      if (removing) maintenanceError(opening, "ALTER PUBLICATION DROP TABLE cannot include a column list");
      do {
        syntaxNode();
        noteTableColumn(member.name);
        const auto field = namePart();
        member.columnOrigins.push_back(field.range);
        member.columns.push_back(field);
      } while (eat(","));
      expect(")");
    }
    if (!excluded && !removing && context_.options.postgresAtLeast(15) && completionNameAhead())
      nameCompletionProbe_->keywords = {"WHERE"};
    if (!excluded && at("WHERE")) {
      if (!context_.options.postgresAtLeast(15))
        fail("publication row filters require PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      const auto where = take().range;
      if (removing) maintenanceError(where, "ALTER PUBLICATION DROP TABLE cannot include a row filter");
      expect("(");
      struct RestoreScope {
        const QualifiedName *&active;
        const QualifiedName *previous;
        ~RestoreScope() { active = previous; }
      } restore{postgresPublicationFilterTable_, std::exchange(postgresPublicationFilterTable_, &member.name)};
      member.filter = expression();
      expect(")");
    }
    member.origin = {begin, previous().range.end};
    if (!at(",") || at("TABLE", 1) || (at("TABLES", 1) && at("IN", 2))) break;
    take();
  }
}

PgPublicationOptions PostgreSQLParser::publicationOptions() {
  PgPublicationOptions options;
  expect("(");
  do {
    syntaxNode();
    if (completionNameAhead()) {
      auto &words = nameCompletionProbe_->keywords;
      words.clear();
      if (!options.publish) words.emplace_back("PUBLISH");
      if (!options.viaPartitionRoot && context_.options.postgresAtLeast(13)) words.emplace_back("PUBLISH_VIA_PARTITION_ROOT");
      if (!options.generatedColumns && context_.options.postgresAtLeast(18)) words.emplace_back("PUBLISH_GENERATED_COLUMNS");
    }
    const auto name = maintenanceOptionName();
    const auto origin = previous().range;
    const auto hasValue = eat("=");
    if (name == "publish") {
      if (options.publish) maintenanceError(origin, "duplicate publication publish option");
      if (!hasValue) fail("publication publish requires an operation list");
      if (completionNameAhead())
        nameCompletionProbe_->keywords = {"INSERT", "UPDATE", "DELETE", "TRUNCATE"};
      const auto value = maintenanceValue();
      options.publish = parseOperations(value.value);
      if (!options.publish) maintenanceError(value.range, "invalid publication operation list");
      else if (options.publish->truncate && !context_.options.postgresAtLeast(11))
        fail("publishing TRUNCATE requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    } else if (name == "publish_via_partition_root") {
      if (!context_.options.postgresAtLeast(13))
        fail("publish_via_partition_root requires PostgreSQL 13 or later", DiagnosticCode::UnsupportedVersion);
      if (options.viaPartitionRoot) maintenanceError(origin, "duplicate publication publish_via_partition_root option");
      if (hasValue && (at(",") || at(")"))) fail("expected a publication Boolean value");
      options.viaPartitionRoot = !hasValue || maintenanceBoolean();
    } else if (name == "publish_generated_columns") {
      if (!context_.options.postgresAtLeast(18))
        fail("publishing generated columns requires PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
      if (options.generatedColumns) maintenanceError(origin, "duplicate publication publish_generated_columns option");
      if (!hasValue) fail("publish_generated_columns requires NONE or STORED");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NONE", "STORED"};
      const auto value = maintenanceValue();
      const auto spelling = asciiUpper(value.value);
      if (spelling == "NONE") options.generatedColumns = PgPublicationGeneratedColumns::None;
      else if (spelling == "STORED") options.generatedColumns = PgPublicationGeneratedColumns::Stored;
      else maintenanceError(value.range, "publish_generated_columns requires NONE or STORED");
    } else fail("unknown PostgreSQL publication option");
  } while (eat(","));
  expect(")");
  return options;
}

std::shared_ptr<const ModelPgPublication> lowerPgPublication(Compilation &c, const PgPublicationSyntax &syntax,
    const NameResolutionContext &names, const CatalogSnapshot *catalog,
    const std::function<QueryId(const Statement &)> &bindPredicate) {
  auto model = std::make_shared<ModelPgPublication>();
  model->action = syntax.action;
  model->nameOrigins = syntax.nameOrigins;
  model->origin = syntax.origin;
  model->ifExists = syntax.ifExists;
  model->dropBehavior = syntax.dropBehavior;
  model->allTables = syntax.allTables;
  model->allSequences = syntax.allSequences;
  model->options = syntax.options;
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted);
  };
  for (const auto &part : syntax.names) model->names.push_back(name(part));
  if (syntax.rename) model->rename = name(*syntax.rename);
  if (syntax.owner) {
    model->owner = BasicPgRoleReference<std::string>{
        syntax.owner->kind, syntax.owner->name ? std::optional<std::string>{name(*syntax.owner->name)} : std::nullopt,
        syntax.owner->origin};
  }
  const bool hasSchema = std::any_of(syntax.members.begin(), syntax.members.end(),
      [](const auto &member) { return member.kind != MemberKind::Table; });
  const auto lowerMembers = [&](const auto &input, auto &output, bool excluded) {
    for (const auto &source : input) {
      checkStop(c);
      auto &member = output.emplace_back();
      member.kind = source.kind;
      member.origin = source.origin;
      member.nameOrigin = source.nameOrigin;
      member.columnOrigins = source.columnOrigins;
      member.inheritance = source.inheritance;
      for (const auto &part : source.name) member.name.push_back(name(part));
      for (const auto &part : source.columns) member.columns.push_back(name(part));
      if (member.kind != MemberKind::Table) continue;

      std::optional<TableDefinition> catalogTable;
      const TableDefinition *table = nullptr;
      if (source.filter) {
        Statement scope;
        scope.range = source.origin;
        scope.where = *source.filter;
        auto &relation = scope.relations.emplace_back();
        relation.range = source.nameOrigin;
        scope.from = 1;
        auto &target = scope.tables.emplace_back();
        target.name = source.name;
        target.range = source.nameOrigin;
        target.inheritance = TableInheritance::Only;
        const auto query = bindPredicate(scope);
        const auto &bound = c.model.at(query - 1);
        member.filter = ModelPgPublicationPredicate{query, bound.where};
        validateFilter(c, bound);
        if (!bound.tables.empty() && bound.tables.front().definition)
          table = bound.tables.front().definition.get();
      } else if (catalog && catalog->current()) {
        catalogTable = catalog->findTable(names, member.name);
        if (catalogTable) table = &*catalogTable;
        if (!table && catalog->tableLookupComplete(names, member.name))
          c.report(DiagnosticCode::UnknownTable, member.nameOrigin, "unknown PostgreSQL publication table");
      }
      if (table) {
        if (table->kind != ObjectKind::Table || table->sessionTemporary || table->postgresUnlogged == true)
          c.report(DiagnosticCode::InvalidQueryShape, member.nameOrigin,
                   "a PostgreSQL publication requires persistent base or partitioned tables");
        if (excluded && table->postgresPartitionChild == true)
          c.report(DiagnosticCode::InvalidQueryShape, member.nameOrigin,
                   "exclude the root partitioned table instead of an individual partition");
        const bool partitioned = table->postgresPartitionStrategy &&
            table->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned;
        if (partitioned && syntax.action == Action::Create &&
            (!syntax.options || !syntax.options->viaPartitionRoot.value_or(false)) &&
            (source.filter || !source.columns.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                   "a partition-root filter or column list requires publish_via_partition_root");
      }
      if (member.columns.empty()) continue;
      if (hasSchema)
        c.report(DiagnosticCode::InvalidQueryShape, member.columnOrigins.front(),
                 "a publication cannot combine a column list with TABLES IN SCHEMA");
      std::unordered_set<std::string_view> used;
      std::unordered_map<std::string_view, PostgresGeneratedStorage> available;
      if (table) {
        available.reserve(table->columns.size());
        for (const auto &column : table->columns) available.emplace(column.name, column.postgresGenerated);
      }
      for (std::size_t i = 0; i < member.columns.size(); ++i) {
        checkStop(c);
        const auto &column = member.columns[i];
        const auto origin = member.columnOrigins[i];
        const auto found = available.find(column);
        if (!used.insert(column).second)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "duplicate publication column: " + column);
        else if (table && table->complete && table->arityKnown && found == available.end())
          c.report(DiagnosticCode::UnknownColumn, origin, "unknown publication column: " + column);
        else if (found != available.end() && found->second == PostgresGeneratedStorage::Virtual)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "a virtual generated column cannot be published: " + column);
      }
    }
  };
  lowerMembers(syntax.members, model->members, false);
  lowerMembers(syntax.exclusions, model->exclusions, true);
  return model;
}

} // namespace navidog::sql::compiler
