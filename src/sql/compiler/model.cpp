#include "db2i.hpp"
#include "vitess_vschema.hpp"
#include "vitess_inspection.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "aggregate_functions.hpp"
#include "index_hints.hpp"
#include "local_scope.hpp"
#include "trino_prepared.hpp"
#include "trino_types.hpp"
#include "mariadb_sequences.hpp"
#include "parser.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_ndb.hpp"
#include "mysql_signal.hpp"
#include "mysql_privileges.hpp"
#include "oracle_grouping.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "oracle_index.hpp"
#include "oracle_partition.hpp"
#include "oracle_privileges.hpp"
#include "oracle_view.hpp"
#include "postgres_explain.hpp"
#include "postgres_extension.hpp"
#include "postgres_maintenance.hpp"
#include "postgres_privileges.hpp"
#include "postgres_publication.hpp"
#include "postgres_subscription.hpp"
#include "postgres_role.hpp"
#include "postgres_temporal_constraints.hpp"
#include "postgres_partition.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_dynamic.hpp"
#include "sqlserver_type_methods.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_syntax.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>

namespace quesail::sql::compiler {
std::vector<std::string> MemoryCatalog::listTableIndexes(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  std::vector<std::string> out;
  const auto table = findTable(ctx, name);
  if (!table || (table->kind != ObjectKind::Table && ctx.dialect != Dialect::SQLServer)) return out;
  for (const auto &object : objects) {
    if (out.size() >= limit) break;
    if (object.kind == CatalogObjectKind::Index && object.database == table->database &&
        object.schema == table->schema && object.parent == table->name)
      out.push_back(object.name);
  }
  return out;
}
std::vector<std::string> MemoryCatalog::listTableStatistics(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  std::vector<std::string> out;
  const auto table = findTable(ctx, name);
  if (!table) return out;
  for (const auto &object : objects) {
    if (out.size() >= limit) break;
    if (object.kind == CatalogObjectKind::Statistic && object.database == table->database &&
        object.schema == table->schema && object.parent == table->name)
      out.push_back(object.name);
  }
  return out;
}
std::vector<std::string> MemoryCatalog::tableIndexKeys(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::string_view index) const {
  const auto table = findTable(ctx, name);
  if (!table) return {};
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Index && object.database == table->database &&
        object.schema == table->schema && object.parent == table->name && object.name == index)
      return object.indexKeys;
  return {};
}
std::vector<CatalogObjectDefinition>
MemoryCatalog::listObjects(const NameResolutionContext &ctx,CatalogObjectKind kind,std::size_t limit) const {
  std::vector<CatalogObjectDefinition> out;
  for(const auto &o:objects) {
    if(out.size()>=limit)break;
    if (o.kind == kind && (kind == CatalogObjectKind::Database || kind == CatalogObjectKind::Role ||
                           ctx.database.empty() || o.database == ctx.database)) out.push_back(o);
  }
  return out;
}
std::optional<SqlType> MemoryCatalog::findMariaDbSequenceType(const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (ctx.dialect != Dialect::MariaDB || name.empty() || name.size() > 2) return {};
  const auto &database = name.size() == 2 ? name.front() : ctx.database;
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Sequence && relationNameEquals(object.database, database) &&
        relationNameEquals(object.name, name.back()) && !object.detail.empty())
      return catalogTypeFromText(Dialect::MariaDB, object.detail);
  return {};
}
std::optional<CatalogObjectDefinition> MemoryCatalog::findOracleSynonym(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return {};
  const auto &owner = name.size() == 2 ? name.front() : ctx.schema;
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Synonym && object.database == ctx.database &&
        object.schema == owner && object.name == name.back()) return object;
  return {};
}
std::vector<TableDefinition>
CatalogSnapshot::matchingRelations(const NameResolutionContext &context,std::size_t limit,
                                   const RelationNameFilter &accept) const {
  auto out=listRelations(context,limit);
  if (accept)
    out.erase(std::remove_if(out.begin(),out.end(),[&](const auto &table) {
      return !accept(table.database,table.schema,table.name,table.kind);
    }),out.end());
  return out;
}
bool oraclePackagedRoutineMatches(const NameResolutionContext &context,
                                  const RoutineDefinition &routine,
                                  const std::vector<std::string> &name) {
  if ((context.dialect != Dialect::Oracle && !context.edbCompatibility) || routine.packageName.empty() ||
      name.size() < 2 || name.size() > 3 || routine.database != context.database)
    return false;
  const auto &owner = name.size() == 3 ? name.front() : context.schema;
  return routine.schema == owner && routine.packageName == name[name.size() - 2] &&
         routine.name == name.back();
}
std::vector<RoutineDefinition>
CatalogSnapshot::matchingRoutines(const NameResolutionContext &context,bool procedure,std::size_t limit,
                                  const RoutineNameFilter &accept) const {
  auto out=listRoutines(context,procedure,limit);
  if (accept)
    out.erase(std::remove_if(out.begin(),out.end(),[&](const auto &routine) {
      return !accept(routine.database,routine.schema,routine.packageName,routine.name);
    }),out.end());
  return out;
}
std::vector<TableDefinition>
MemoryCatalog::listRelations(const NameResolutionContext &context,
                             std::size_t limit) const {
  return matchingRelations(context,limit,{});
}
std::vector<TableDefinition>
MemoryCatalog::matchingRelations(const NameResolutionContext &context,std::size_t limit,
                                 const RelationNameFilter &accept) const {
  std::vector<TableDefinition> out;
  for (const auto &t : tables) {
    if (out.size() >= limit)
      break;
    if ((context.database.empty() || t.database == context.database) &&
        (!accept || accept(t.database,t.schema,t.name,t.kind)))
      out.push_back(t);
  }
  return out;
}
std::vector<RoutineDefinition>
MemoryCatalog::listRoutines(const NameResolutionContext &context,
                            bool procedure, std::size_t limit) const {
  return matchingRoutines(context,procedure,limit,{});
}
std::vector<RoutineDefinition>
MemoryCatalog::matchingRoutines(const NameResolutionContext &context,bool procedure,std::size_t limit,
                                const RoutineNameFilter &accept) const {
  std::vector<RoutineDefinition> out;
  for (const auto &t : routines) {
    if (out.size() >= limit)
      break;
    if ((context.database.empty() || t.database == context.database) &&
        t.procedure == procedure && (!accept || accept(t.database,t.schema,t.packageName,t.name)))
      out.push_back(t);
  }
  return out;
}

std::optional<TableDefinition>
MemoryCatalog::findTable(const NameResolutionContext &ctx,
                         const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 3)
    return {};
  std::string database = ctx.database, schema = ctx.schema;
  if (name.size() == 3) {
    database = name[0];
    schema = name[1];
  } else if (name.size() == 2) {
    if ((isMySqlDialect(ctx.dialect) && !ctx.separateMySqlSchema) ||
        ctx.dialect == Dialect::SQLite || ctx.dialect == Dialect::CnosDb)
      database = name[0];
    else
      schema = name[0];
  }
  for (const auto &t : tables)
    if (t.database == database && t.schema == schema && t.name == name.back())
      return t;
  return {};
}
std::vector<RoutineDefinition>
MemoryCatalog::findRoutines(const NameResolutionContext &ctx,
                            const std::vector<std::string> &name,
                            bool procedure) const {
  std::vector<RoutineDefinition> found;
  if (name.empty() || name.size() > 3)
    return found;
  const auto database = name.size() == 3 ? name[0] : ctx.database;
  const auto schema = name.size() > 1 ? name[name.size() - 2] : ctx.schema;
  for (const auto &routine : routines)
    if (routine.procedure == procedure && (routine.packageName.empty()
        ? routine.database == database && routine.schema == schema && routine.name == name.back()
        : oraclePackagedRoutineMatches(ctx, routine, name)))
      found.push_back(routine);
  return found;
}
std::vector<std::size_t> relationLeaves(const ModelStatement &query, RelationId root,
                                       const std::function<void()> &checkCancellation) {
  std::vector<std::size_t> result;
  std::vector<RelationId> work{root};
  while (!work.empty()) {
    checkCancellation();
    const auto id = work.back();
    work.pop_back();
    const auto &relation = query.relations.at(id - 1);
    if (!relation.left) {
      result.push_back(relation.table);
    } else {
      work.push_back(relation.right);
      work.push_back(relation.left);
    }
  }
  return result;
}
namespace {
std::string identifier(const Compilation &c, const NamePart &name) {
  const bool preserveQuotedCase = name.quoted && (c.options.extension != SqlExtension::Redshift ||
      (c.names.redshiftSuperSettings && c.names.redshiftSuperSettings->caseSensitiveIdentifiers));
  return canonicalIdentifier(c.dialect, c.ast.identifier(name.identifier),
                             preserveQuotedCase);
}
std::vector<std::string> qualified(const Compilation &c,
                                   const QualifiedName &name) {
  std::vector<std::string> result;
  for (const auto &p : name)
    result.push_back(identifier(c, p));
  return result;
}
std::optional<bool> mySqlTransitionRow(const NameResolutionContext &context, const ModelExpression &value) {
  if (!context.mySqlTriggerRows || value.kind != ExprKind::Name || value.name.size() != 2) return {};
  const auto qualifier = asciiUpper(value.name.front());
  if (qualifier == "NEW") return true;
  if (qualifier == "OLD") return false;
  return {};
}
ValueType literalType(const ModelExpression &e) {
  switch (e.kind) {
  case ExprKind::Null:
    return ValueType::Null;
  case ExprKind::BinaryLiteral:
    return ValueType::Binary;
  case ExprKind::MergeAction:
  case ExprKind::String:
    return ValueType::String;
  case ExprKind::Boolean:
  case ExprKind::Exists:
    return ValueType::Boolean;
  case ExprKind::VitessSequenceValue:
    return ValueType::Integer;
  case ExprKind::Db2iRelativeRecordNumber:
    return ValueType::Decimal;
  case ExprKind::HierarchyValue:
  case ExprKind::OracleSequenceValue:
    return ValueType::Decimal;
  case ExprKind::OracleCursorAttribute:
    return e.value == "ROWCOUNT" || oracleBulkCursorAttribute(e.value) ? ValueType::Integer : ValueType::Boolean;
  case ExprKind::Number:
    return e.value.find_first_of(".eE") == std::string::npos
               ? ValueType::Integer
               : ValueType::Decimal;
  default:
    return ValueType::Unknown;
  }
}
std::optional<SourceRange> trinoColumnOrQuery(Compilation &context, ExprId root) {
  if (!root) return {};
  auto pending = std::vector<ExprId>{root};
  while (!pending.empty()) {
    checkStop(context);
    const auto &expression = context.ast.expression(pending.back());
    pending.pop_back();
    if (expression.kind == ExprKind::Name || expression.kind == ExprKind::Star || expression.query)
      return expression.range;
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return {};
}
void inspectPreparedSource(const Compilation &owner, const ModelExpression &source, ModelPrepared &prepared) {
  if (source.kind != ExprKind::String)
    return;
  Compilation text(owner.dialect, source.value, owner.options, "<prepared statement>");
  lex(text);
  if (!text.diagnostics.empty())
    return;
  bool statement = false, terminated = false;
  std::size_t parameters = 0;
  bool preservesHandles = false;
  for (const auto &token : text.tokens) {
    if (token.kind == TokenKind::Comment || token.kind == TokenKind::End)
      continue;
    if (terminated)
      return; // Compound or multiple statements require full parsing.
    if (token.kind == TokenKind::Symbol && token.value == ";") {
      if (!statement) return;
      terminated = true;
      continue;
    }
    if (!statement && token.kind == TokenKind::Word) {
      const auto first = asciiUpper(token.value);
      preservesHandles = first == "SELECT" || first == "INSERT" || first == "UPDATE" ||
                         first == "DELETE" || first == "REPLACE";
    }
    statement = true;
    parameters += token.kind == TokenKind::Parameter && token.value == "?";
  }
  if (statement) {
    prepared.parameterCount = parameters;
    prepared.preservesHandles = preservesHandles;
  }
}
struct CteBinding {
  QueryId query = 0;
  std::shared_ptr<const TableDefinition> table;
  QueryId recursiveOwner = 0, recursiveMember = 0;
  CteMaterialization materialization = CteMaterialization::Default;
  bool hasRows = true;
  bool derbyTransition = false;
};
struct Ctes {
  const Ctes *parent = nullptr;
  std::unordered_map<std::string, CteBinding> local;
  std::size_t mySqlWithClauses = 0;

  const Ctes *visibleScope() const { return local.empty() ? parent : this; }
  const CteBinding *find(const std::string &key) const {
    for (auto *scope = visibleScope(); scope; scope = scope->parent) {
      const auto found = scope->local.find(key);
      if (found != scope->local.end()) return &found->second;
    }
    return nullptr;
  }
};
struct ShapeColumn {
  std::string name;
  ValueType type;
  std::vector<ColumnBinding> bindings;
  bool hidden = false;
};
struct Shape {
  std::vector<ShapeColumn> columns;
  bool complete = true, arityKnown = true;
  bool hasRightOuter = false;
};
using Visible = std::vector<std::size_t>;
struct Frame {
  const ModelSelect *query;
  Visible visible;
  std::shared_ptr<const Shape> shape;
};
using Frames = std::vector<Frame>;
struct PendingExpressions {
  std::unordered_map<ExprId, QueryId> queries;
  // A dotted T-SQL invocation can name a column method or a scalar function.
  // Keep the receiver's token span until the visible FROM inputs are bound.
  std::unordered_map<ExprId, SourceRange> sqlServerReceivers;
};

class Lowering {
public:
  Lowering(Compilation &c, const CatalogSnapshot *catalog,
           const NameResolutionContext &names, std::vector<QueryId> &bindingOrder)
      : c(c), catalog(catalog), names(names),
        foldCteCase(c.dialect == Dialect::SQLite || c.dialect == Dialect::Trino || c.dialect == Dialect::GoogleSql ||
                    c.options.extension == SqlExtension::DuckDb ||
                    (c.dialect != Dialect::CouchbaseSql && catalog && catalog->relationNameEquals("A", "a"))),
        bindingOrder(bindingOrder) {}
  QueryId run(const SelectStatement &s, const Ctes &parentCtes = {}, Frames outer = {},
              const CommonTableExpression *recursiveCte = nullptr, bool commandBody = false,
              bool oracleSequenceProjection = false, Ctes *mySqlQueryCtes = nullptr) {
    checkStop(c);
    if (++loweringDepth > c.options.limits.nesting)
      limit("query lowering depth limit exceeded");
    struct LeaveDepth {
      std::size_t &depth;
      ~LeaveDepth() { --depth; }
    } leaveDepth{loweringDepth};
    struct RestoreHistoricalRead {
      bool &active;
      bool enclosing;
      ~RestoreHistoricalRead() { active = enclosing; }
    } restoreHistoricalRead{names.cockroachHistoricalRead, names.cockroachHistoricalRead};
    names.cockroachHistoricalRead |= s.systemTime != 0;
    // A real subquery starts a new scope. Native MySQL visits parenthesized
    // query expressions and set operands in one unit, replacing its active
    // WITH list whenever it encounters another clause.
    Ctes ownCtes{parentCtes.visibleScope(), {}};
    auto &ctes = mySqlQueryCtes ? *mySqlQueryCtes : ownCtes;
    if (c.dialect == Dialect::MySQL && c.options.extension == SqlExtension::None) {
      mySqlQueryCtes = &ctes;
      if (!s.ctes.empty()) {
        ctes.local.clear();
        ++ctes.mySqlWithClauses;
      }
    }
    if (c.model.queries.size() >= c.options.limits.queries)
      limit("query count limit exceeded");
    ModelSelect m;
    m.id = static_cast<QueryId>(c.model.queries.size() + 1);
    c.model.queries.emplace_back(); // Reserve ID before descending; never
                                    // retain arena references.
    m.kind = s.kind;
    m.synapseCompatibility = s.synapseCompatibility;
    m.pinotOptions = s.pinotOptions;
    if (s.drillCommand) {
      const auto &command = *s.drillCommand;
      auto workspace = qualified(c, command.workspace);
      for (auto &part : workspace)
        part = canonicalIdentifier(Dialect::PostgreSQL, std::move(part), false);
      m.drillCommand = BasicDrillCommand<std::vector<std::string>>{
          command.kind, std::move(workspace), command.pattern, command.origin, command.quoting};
    }
    if (s.ydbDeclaration) {
      const auto &declaration = *s.ydbDeclaration;
      m.ydbDeclaration = BasicYdbDeclaration<std::vector<std::string>>{
          declaration.name, lowerTypeSpec(c, declaration.type), declaration.optional,
          declaration.origin, declaration.nameOrigin};
    }
    m.mySqlQueryGroup = s.mySqlQueryGroup;
    m.mariaDbDual = s.mariaDbDual;
    if (m.mariaDbDual) {
      for (const auto &projection : s.projections) {
        const auto &value = c.ast.expression(projection.expression);
        if (value.kind == ExprKind::Star) {
          c.report(DiagnosticCode::InvalidQueryShape, value.range, "MariaDB DUAL does not expose table columns");
          break;
        }
      }
    }
    m.iotDbRead = s.iotDbRead;
    m.iotDbAlignedWrite = s.iotDbAlignedWrite;
    if (s.iotDbCommand) {
      auto native = std::make_shared<BasicIoTDbTreeCommand<std::string>>();
      native->kind = s.iotDbCommand->kind;
      native->withDatabase = s.iotDbCommand->withDatabase;
      for (const auto &path : s.iotDbCommand->paths)
        native->paths.push_back({qualified(c, path.parts), path.wildcards});
      m.iotDbCommand = std::move(native);
    }
    m.h2Explain = s.h2Explain;
    if (c.dialect == Dialect::H2) {
      m.h2ActiveMode = c.options.extension;
      m.h2SetMode = s.h2SetMode;
      if (s.h2SetMode) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.mysqlNdbDisk) {
      const auto &source = *s.mysqlNdbDisk;
      auto command = std::make_shared<BasicMySqlNdbDiskCommand<std::string>>();
      command->object = source.object;
      command->operation = source.operation;
      command->name = identifier(c, source.name);
      if (source.logfileGroup) command->logfileGroup = identifier(c, *source.logfileGroup);
      command->file = source.file;
      command->engine = source.engine;
      command->comment = source.comment;
      command->parameters = source.parameters;
      command->dropFile = source.dropFile;
      command->wait = source.wait;
      command->nameOrigin = source.nameOrigin;
      command->fileOrigin = source.fileOrigin;
      command->logfileGroupOrigin = source.logfileGroupOrigin;
      m.mysqlNdbDisk = std::move(command);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    m.db2Explain = s.db2Explain;
    m.mysqlExplain = s.mysqlExplain;
    m.vitessExplain = s.vitessExplain;
    m.tiDbExplain = s.tiDbExplain;
    m.trinoExplain = s.trinoExplain;
    if (m.trinoExplain) {
      if (const auto error = trinoExplainError(*m.trinoExplain, c.options.extension); !error.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.trinoExplain->origin, std::string(error));
    }
    m.damengReadOnly = s.damengReadOnly;
    if (s.damengIdentityInsert) {
      const auto &command = *s.damengIdentityInsert;
      const auto table = qualified(c, command.table);
      const auto found = catalog ? catalog->findTable(names, table) : std::nullopt;
      if (found && (found->kind != ObjectKind::Table ||
                    (found->damengGeneratedColumn && found->damengGeneratedColumn->kind != IdentityKind::Identity)))
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "SET IDENTITY_INSERT requires a table with an identity column");
      if (!found && catalog && catalog->tableLookupComplete(names, table))
        c.report(DiagnosticCode::UnknownTable, command.origin, "IDENTITY_INSERT target is not in the catalog");
      m.damengIdentityInsert = BasicDamengIdentityInsert<std::vector<std::string>>{
          table, command.enabled, command.replaceNull, command.origin};
    }
    if (s.damengExplain) {
      const auto &command = *s.damengExplain;
      auto &lowered = m.damengExplain.emplace();
      lowered.structured = command.structured;
      lowered.origin = command.origin;
      if (command.planName) lowered.planName = identifier(c, *command.planName);
      if (s.source && command.structured && c.ast.query(s.source).kind == StatementKind::Merge)
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "Dameng MERGE requires the text EXPLAIN form");
    }
    if (s.oceanBaseExplain) {
      const auto &command = *s.oceanBaseExplain;
      m.oceanBaseExplain = BasicOceanBaseExplain<std::vector<std::string>>{
          command.mode, command.pretty, qualified(c, command.into), command.statementId, command.origin};
    }
    m.cockroachExplain = s.cockroachExplain;
    m.h2TableCall = s.h2TableCall;
    m.postgresExplain = s.postgresExplain;
    if (s.postgresCursor) {
      const auto &syntax = *s.postgresCursor;
      auto cursor = std::make_shared<ModelPgCursor>();
      cursor->action = syntax.action;
      if (syntax.action != PgCursorAction::Close || !syntax.all)
        cursor->name = identifier(c, syntax.name);
      cursor->sensitivity = syntax.sensitivity;
      cursor->scroll = syntax.scroll;
      cursor->direction = syntax.direction;
      cursor->hold = syntax.hold;
      cursor->count = syntax.count;
      cursor->all = syntax.all;
      cursor->binary = syntax.binary;
      m.postgresCursor = std::move(cursor);
    }
    if (const auto &syntax = s.sqlServerCursor) {
      auto target = std::make_shared<ModelSqlServerCursor>();
      target->action = syntax->action;
      target->reference = syntax->reference;
      target->name = identifier(c, syntax->name);
      target->nameOrigin = syntax->name.range;
      target->scope = syntax->scope;
      target->scroll = syntax->scroll;
      target->storage = syntax->storage;
      target->access = syntax->access;
      target->tail = syntax->tail;
      target->insensitive = syntax->insensitive;
      target->isoScroll = syntax->isoScroll;
      target->typeWarning = syntax->typeWarning;
      target->fetch = syntax->fetch;
      target->offset = syntax->offset;
      const auto local = [&](std::string_view spelling) -> std::uint32_t {
        for (const auto &symbol : c.names.localSymbols())
          if (symbol.name.size() == 1 && asciiUpper(symbol.name.front()) == asciiUpper(spelling))
            return symbol.symbol;
        return 0;
      };
      if (target->reference == CursorReferenceKind::Variable) target->localSymbol = local(target->name);
      if (syntax->offsetVariable) {
        target->offsetVariable = identifier(c, *syntax->offsetVariable);
        target->offsetSymbol = local(*target->offsetVariable);
        target->offsetOrigin = syntax->offsetVariable->range;
      }
      for (const auto &destination : syntax->destinations) {
        target->destinations.push_back(identifier(c, destination));
        target->destinationSymbols.push_back(local(target->destinations.back()));
        target->destinationOrigins.push_back(destination.range);
      }
      for (const auto &column : syntax->updateColumns) {
        target->updateColumns.push_back(qualified(c, column));
        target->updateOrigins.push_back({column.front().range.begin, column.back().range.end});
      }
      m.sqlServerCursor = std::move(target);
    }
    m.fixedJoinOrder = s.fixedJoinOrder;
    m.oracleSession = s.oracleSession;
    m.sqlServerSet = s.sqlServerSet;
    if (m.sqlServerSet) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.db2Schema = s.db2Schema;
    m.db2zStorage = s.db2zStorage;
    if (m.db2Schema && isDb2ForI(c.options.extension) &&
        m.db2Schema->kind != Db2SchemaValueKind::Default && m.db2Schema->value == "*LIBL")
      c.report(DiagnosticCode::InvalidQueryShape, m.db2Schema->origin,
               "SET SCHEMA DEFAULT selects the IBM i library list");
    m.postgresSearchPath = s.postgresSearchPath;
    m.informixDatabaseSession = s.informixDatabaseSession;
    if (m.informixDatabaseSession) m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.useSchema) {
      m.useSchema = identifier(c, *s.useSchema);
      if (c.dialect == Dialect::H2 || c.dialect == Dialect::MonetDb)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.kind == StatementKind::UseSchema && c.dialect == Dialect::Derby)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.vitessTarget) m.vitessTarget = lowerVitessTarget(c, *s.vitessTarget);
    if (s.vitessVSchema) {
      m.vitessVSchema = lowerVitessVSchema(c, *s.vitessVSchema);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.postgresRuntimeSetting = s.postgresRuntimeSetting;
    if (m.postgresRuntimeSetting && m.postgresRuntimeSetting->system)
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.postgresNotification) {
      const auto &syntax = *s.postgresNotification;
      auto notification = std::make_shared<BasicPgNotification<std::string>>();
      if (syntax.channel) notification->channel = identifier(c, *syntax.channel);
      notification->payload = syntax.payload;
      notification->payloadOrigin = syntax.payloadOrigin;
      m.postgresNotification = std::move(notification);
    }
    if (s.postgresRole) {
      m.postgresRole = std::make_shared<const ModelPgRole>(lowerPostgresRole(c, *s.postgresRole));
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleStorage) {
      const auto &source = *s.oracleStorage;
      auto storage = std::make_shared<ModelOracleStorage>();
      static_cast<OracleStorageOptions &>(*storage) = source;
      if (source.name) storage->name = identifier(c, *source.name);
      if (source.rename) storage->rename = identifier(c, *source.rename);
      if (source.group) storage->group = identifier(c, *source.group);
      m.oracleStorage = std::move(storage);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.postgresEventTrigger) {
      const auto &source = *s.postgresEventTrigger;
      auto trigger = std::make_shared<ModelPgEventTrigger>();
      static_cast<PgEventTriggerOptions &>(*trigger) = source;
      trigger->name = identifier(c, source.name);
      trigger->function = qualified(c, source.function);
      if (source.rename) trigger->rename = identifier(c, *source.rename);
      if (source.owner) {
        const auto &role = *source.owner;
        trigger->owner = BasicPgRoleReference<std::string>{role.kind, {}, role.origin};
        if (role.name) trigger->owner->name = identifier(c, *role.name);
      }
      if (!trigger->function.empty() && catalog) {
        const auto routines = catalog->findRoutines(names, trigger->function, false);
        if (!routines.empty() && std::none_of(routines.begin(), routines.end(), [](const auto &routine) {
              return routine.maxArguments == 0 &&
                  (routine.kind == RoutineKind::EventTriggerFunction || routine.kind == RoutineKind::Unknown);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, trigger->functionOrigin,
                   "event trigger callback must take no arguments and return event_trigger");
        if (routines.empty() && catalog->routineLookupComplete(names, trigger->function, false))
          c.report(DiagnosticCode::UnknownRoutine, trigger->functionOrigin,
                   "event trigger callback not found in the supplied catalog");
      }
      m.postgresEventTrigger = std::move(trigger);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.postgresForeignData) {
      const auto &source = *s.postgresForeignData;
      auto data = std::make_shared<ModelPgForeignData>();
      static_cast<PgForeignDataOptions &>(*data) = source;
      const auto name = [&](const auto &value) -> std::optional<std::string> {
        return value ? std::optional<std::string>{identifier(c, *value)} : std::nullopt;
      };
      const auto role = [&](const auto &value) -> std::optional<BasicPgRoleReference<std::string>> {
        return value ? std::optional{BasicPgRoleReference<std::string>{value->kind, name(value->name), value->origin}}
                     : std::nullopt;
      };
      const auto callback = [&](const auto &value) -> std::optional<std::vector<std::string>> {
        return value ? std::optional{qualified(c, *value)} : std::nullopt;
      };
      data->name = name(source.name);
      data->server = name(source.server);
      data->wrapper = name(source.wrapper);
      data->namespaceTarget = name(source.namespaceTarget);
      data->rename = name(source.rename);
      data->principal = role(source.principal);
      data->owner = role(source.owner);
      data->handler = callback(source.handler);
      data->validator = callback(source.validator);
      data->connection = callback(source.connection);
      for (const auto &table : source.tables) data->tables.push_back(identifier(c, table));
      m.postgresForeignData = std::move(data);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleDatabaseLink) {
      const auto &syntax = *s.oracleDatabaseLink;
      auto link = std::make_shared<ModelOracleDatabaseLink>();
      static_cast<OracleDatabaseLinkOptions &>(*link) = syntax;
      const auto lower = [&](const auto &identity) -> std::optional<ModelOracleDatabaseLink::Identity> {
        if (!identity) return {};
        return ModelOracleDatabaseLink::Identity{
            identity->password ? identifier(c, identity->user) : std::string{},
            identity->password, qualified(c, identity->credential), identity->origin};
      };
      link->connection = lower(syntax.connection);
      link->authentication = lower(syntax.authentication);
      if (syntax.edbOwner) {
        const auto &owner = *syntax.edbOwner;
        link->edbOwner = ModelOracleDatabaseLink::Owner{owner.kind,
            owner.name ? std::optional{identifier(c, *owner.name)} : std::nullopt, owner.origin};
      }
      m.oracleDatabaseLink = std::move(link);
      m.transactionEffect = c.options.extension == SqlExtension::EdbAdvancedServer
          ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    if (s.oracleSynonym) {
      const auto &syntax = *s.oracleSynonym;
      auto synonym = std::make_shared<ModelOracleSynonym>();
      synonym->action = syntax.action;
      synonym->name = qualified(c, syntax.name);
      synonym->target = qualified(c, syntax.target);
      synonym->databaseLink = qualified(c, syntax.databaseLink);
      const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
      if (!edb) for (auto &part : synonym->databaseLink) part = asciiUpper(part);
      synonym->newOwner = qualified(c, syntax.newOwner);
      synonym->nameOrigin = syntax.nameOrigin;
      synonym->targetOrigin = syntax.targetOrigin;
      synonym->sharing = syntax.sharing;
      synonym->editionable = syntax.editionable;
      synonym->publicSynonym = syntax.publicSynonym;
      synonym->replace = syntax.replace;
      synonym->guarded = syntax.guarded;
      synonym->force = syntax.force;
      if (!edb && synonym->action == OracleSynonymAction::Create && !synonym->publicSynonym &&
          synonym->databaseLink.empty() && !synonym->name.empty() && !synonym->target.empty()) {
        const auto owner = [&](const auto &parts) -> const std::string & {
          return parts.size() == 2 ? parts.front() : names.schema;
        };
        if (synonym->name.back() == synonym->target.back() && owner(synonym->name) == owner(synonym->target))
          c.report(DiagnosticCode::InvalidQueryShape, synonym->targetOrigin,
                   "an Oracle private synonym cannot name itself as its target");
      }
      m.oracleSynonym = std::move(synonym);
      m.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    m.postgresWalWait = s.postgresWalWait;
    m.mysqlSignal = s.mysqlSignal;
    if (m.mysqlSignal) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.mysqlSetTargets = s.mysqlSetTargets;
    m.mysqlLoadData = s.mysqlLoadData;
    if (m.mysqlLoadData) m.transactionEffect = TransactionEffect::Dynamic;
    m.mysqlFileOutput = s.mysqlFileOutput;
    if (m.mysqlFileOutput || s.mysqlSelectInto)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.mysqlSelectInto) {
      auto into = std::make_shared<MySqlSelectInto>(*s.mysqlSelectInto);
      for (auto &target : into->targets) {
        checkStop(c);
        if (target.userVariable) continue;
        const auto *symbol = localBinding(canonicalLocalName({target.name}, activeProfile()));
        if (!symbol || !symbol->symbol)
          c.report(DiagnosticCode::UnknownColumn, target.origin,
                   "undeclared procedural variable: " + target.name);
        else if (!symbol->writable || symbol->record)
          c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                   "SELECT INTO requires a writable scalar variable: " + target.name);
        else target.localSymbol = symbol->symbol;
      }
      m.mysqlSelectInto = std::move(into);
    }
    if (m.mysqlSetTargets) {
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      for (const auto &target : *m.mysqlSetTargets)
        if (target.kind != MySqlSetTargetKind::UserVariable && target.name.size() == 1 &&
            asciiUpper(target.name.front()) == "AUTOCOMMIT" &&
            (target.scope == MySqlSetScope::Implicit || target.scope == MySqlSetScope::Session))
          m.transactionEffect = TransactionEffect::Dynamic;
    }
    m.db2SetPath = s.db2SetPath;
    m.db2SetIsolation = s.db2SetIsolation;
    m.db2SetLockTimeout = s.db2SetLockTimeout;
    if (m.db2Schema || m.db2SetPath || m.db2SetIsolation || m.db2SetLockTimeout)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.firebirdSession = s.firebirdSession;
    if (m.firebirdSession)
      m.transactionEffect = std::holds_alternative<FirebirdSessionReset>(m.firebirdSession->action)
          ? TransactionEffect::Dynamic : TransactionEffect::NonTransactionalWithoutCommit;
    if (s.oracleRoutineAlter) {
      const auto &syntax = *s.oracleRoutineAlter;
      auto &alter = m.oracleRoutineAlter.emplace();
      alter.object = syntax.object;
      alter.name = qualified(c, syntax.name);
      alter.nameOrigin = syntax.nameOrigin;
      alter.ifExists = syntax.ifExists;
      alter.compile = syntax.compile;
      alter.debug = syntax.debug;
      alter.reuseSettings = syntax.reuseSettings;
      alter.part = syntax.part;
      alter.editionable = syntax.editionable;
      alter.settings = syntax.settings;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (!alter.ifExists && alter.object != OracleRoutineObject::Package && catalog && catalog->current()) {
        const bool procedure = alter.object == OracleRoutineObject::Procedure;
        if (catalog->routineLookupComplete(names, alter.name, procedure) &&
            catalog->findRoutines(names, alter.name, procedure).empty())
          c.report(DiagnosticCode::UnknownRoutine, alter.nameOrigin, "standalone Oracle routine does not exist");
      }
    }
    if (s.transaction) {
      const auto &syntax = *s.transaction;
      auto &control = m.transaction.emplace();
      control.action = syntax.action;
      control.mode = syntax.mode;
      control.isolation = syntax.isolation;
      control.access = syntax.access;
      control.chain = syntax.chain;
      control.release = syntax.release;
      control.deferrable = syntax.deferrable;
      control.consistentSnapshot = syntax.consistentSnapshot;
      control.snapshotAtBegin = syntax.snapshotAtBegin;
      control.constraintsDeferred = syntax.constraintsDeferred;
      for (const auto &name : syntax.constraintNames) control.constraintNames.push_back(qualified(c, name));
      control.tiDbSnapshot = syntax.tiDbSnapshot;
      control.tiDbExplicitSession = syntax.tiDbExplicitSession;
      control.cockroachPriority = syntax.cockroachPriority;
      control.cockroachTimestamp = syntax.cockroachTimestamp;
      control.cockroachSnapshotOrigin = syntax.cockroachSnapshotOrigin;
      if (syntax.oracleRollbackSegment) control.oracleRollbackSegment = identifier(c, *syntax.oracleRollbackSegment);
      control.oracleTransactionName = syntax.oracleTransactionName;
      control.oracleNationalName = syntax.oracleNationalName;
      control.oracleOptionsRange = syntax.oracleOptionsRange;
      control.oracleTransactionNameRange = syntax.oracleTransactionNameRange;
      if (syntax.name) control.name = identifier(c, *syntax.name);
      if (c.dialect == Dialect::MonetDb && control.access == TransactionAccess::ReadOnly)
        c.report(DiagnosticCode::InvalidQueryShape, s.range, "MonetDB does not support read-only transactions");
      m.transactionEffect = TransactionEffect::ExplicitControl;
    }
    m.role = s.role;
    if (m.role && m.role->scope == RoleScope::AccountDefault)
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    m.recursiveWith = s.recursiveWith;
    m.tableQuery = s.tableQuery;
    m.valuesQuery = s.valuesQuery;
    m.db2Read = s.db2Read;
    if (s.derbyCursor) {
      const auto &written = *s.derbyCursor;
      auto &cursor = m.derbyCursor.emplace();
      cursor.mode = written.mode;
      cursor.isolation = written.isolation;
      cursor.origin = written.origin;
      for (const auto &column : written.columns) cursor.columns.push_back(identifier(c, column));
    }
    m.sapAseIsolation = s.sapAseIsolation;
    if (m.sapAseIsolation && (loweringDepth != 1 || s.sqlServerOutput))
      c.report(DiagnosticCode::InvalidQueryShape, m.sapAseIsolation->origin,
               "SAP ASE AT ISOLATION requires an outer SELECT without FOR BROWSE");
    m.db2WriteIsolation = s.db2WriteIsolation;
    for (const auto &lock : s.rowLocks) {
      ModelRowLock out{lock.strength, lock.wait, {}, lock.legacyShare, lock.origin,
                       lock.waitSeconds, lock.explicitWait, lock.checkAtCommit};
      for (const auto &target : lock.targets)
        out.targets.push_back(qualified(c, target));
      const auto *interval = lock.explicitWait ? &lock.explicitWait->interval :
          lock.waitSeconds ? &*lock.waitSeconds : nullptr;
      if (c.dialect == Dialect::Oracle && interval &&
          (interval->size() > 10 || (interval->size() == 10 && *interval > "4294967295")))
        c.report(DiagnosticCode::InvalidQueryShape, lock.origin, "Oracle WAIT interval exceeds the unsigned 32-bit range");
      m.rowLocks.push_back(std::move(out));
    }
    if (!m.rowLocks.empty() &&
        ((s.valuesQuery && c.dialect != Dialect::MySQL) ||
         (s.setOperation && !isMySqlDialect(c.dialect) && c.dialect != Dialect::H2)))
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "row locking cannot be applied to a set operation or VALUES");
    if (!m.rowLocks.empty() && c.dialect == Dialect::Oracle &&
        c.options.extension != SqlExtension::Dameng && s.limit.syntax != LimitSyntax::None)
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "Oracle FOR UPDATE cannot be combined with OFFSET or FETCH in the 19c baseline");
    m.sqlServerValueConstructor = s.sqlServerValueConstructor;
    m.routine = qualified(c, s.routine);
    m.sourceFile = c.source.name();
    m.origin = s.range;
    m.insertSource = s.insertSource;
    m.identityOverride = s.identityOverride;
    if (s.firebirdUpsert)
      m.firebirdUpsert = BasicFirebirdUpsert<std::string>{
          qualified(c, s.firebirdUpsert->matching), s.firebirdUpsert->origin, s.firebirdUpsert->matchingOrigin};
    m.firebirdReturning = s.firebirdReturning;
    m.modifiers = s.modifiers;
    for (const auto &col : s.columns)
      m.columns.push_back(identifier(c, col));
    m.h2Replace = s.h2Replace;
    if (s.h2MergeKeys) {
      auto &keys = m.h2MergeKeys.emplace();
      for (const auto &key : *s.h2MergeKeys) keys.push_back(identifier(c, key));
    }
    for (const auto &target : s.deleteTargets)
      m.deleteTargets.push_back(qualified(c, target));
    if ((c.dialect == Dialect::Oracle || c.dialect == Dialect::TiDB || c.dialect == Dialect::Db2 || c.dialect == Dialect::Trino ||
         c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::Firebird || c.dialect == Dialect::Drill ||
         c.dialect == Dialect::Cassandra || c.dialect == Dialect::Pinot || c.dialect == Dialect::SqlAnywhere ||
         c.dialect == Dialect::H2 || c.dialect == Dialect::Informix || c.dialect == Dialect::MonetDb ||
         names.separateMySqlSchema || c.options.extension == SqlExtension::Vitess) &&
        loweringDepth == 1)
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
        names = script->namesAtStatement(std::move(names));
    names.cockroachHistoricalRead |= bool(names.cockroachTransactionTimestamp);
    if (c.dialect == Dialect::SQLServer && loweringDepth == 1) {
      auto language = c.options;
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
        script->applyLanguageOptions(language);
        const auto batch = script->namesAtStatement({});
        names.sqlServerTables = batch.sqlServerTables;
        names.sqlServerScalars = batch.sqlServerScalars;
        names.sqlServerScalarsComplete = batch.sqlServerScalarsComplete;
      }
      names.sqlServerAnsiNulls = language.sqlServerAnsiNulls;
      names.synapseMultiColumnDistribution = language.synapseMultiColumnDistribution;
      names.sqlServerQuotedIdentifier = language.tsqlQuotedIdentifier();
      scalarDeclarationNames.clear();
      if (s.sqlServerScalarDeclarations)
        for (const auto &declaration : *s.sqlServerScalarDeclarations) {
          const auto &variable = declaration.variable;
          if (!scalarDeclarationNames.insert(scalarNameKey(variable.name)).second)
            c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                     "SQL Server variable is already declared in this statement: " + variable.name);
        }
    }
    if (s.db2iLabel) m.db2iLabel = lowerDb2iLabel(c, *s.db2iLabel, names, catalog);
    m.context = names;
    m.sqlAnywhereSetting = s.sqlAnywhereSetting;
    if (s.sqlAnywhereSetting)
      m.transactionEffect = s.sqlAnywhereSetting->temporary ? TransactionEffect::NonTransactionalWithoutCommit
                                                            : TransactionEffect::ImplicitCommit;
    if (s.sqlAnywhereVariable) {
      const auto &syntax = *s.sqlAnywhereVariable;
      auto &variable = m.sqlAnywhereVariable.emplace();
      variable.action = syntax.action;
      variable.name = qualified(c, syntax.name);
      variable.database = syntax.database;
      variable.replace = syntax.replace;
      variable.existenceGuard = syntax.existenceGuard;
      variable.origin = syntax.origin;
      variable.nameOrigin = syntax.nameOrigin;
      if (syntax.type)
        variable.type = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c, *syntax.type));
      m.transactionEffect = syntax.database && syntax.action != SqlAnywhereVariableAction::Assign
          ? TransactionEffect::ImplicitCommit : TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.ksqlQuery = s.ksqlQuery;
    if (s.netezzaMaintenance) {
      const auto &command = *s.netezzaMaintenance;
      auto &out = m.netezzaMaintenance.emplace();
      out.table = qualified(c, command.table);
      for (const auto &column : command.columns) out.columns.push_back(identifier(c, column));
      out.groom = command.groom;
      out.reclaim = command.reclaim;
      out.backupSet = command.backupSet;
      out.origin = command.origin;
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.sqlAnywhereCursor) {
      const auto &cursor = *s.sqlAnywhereCursor;
      auto &out = m.sqlAnywhereCursor.emplace();
      out.mode = cursor.mode;
      out.origin = cursor.origin;
      for (const auto &column : cursor.columns) out.columns.push_back(identifier(c, column));
    }
    if (s.sqlServerScalarDeclarations) {
      auto declarations = std::make_shared<std::vector<ModelSqlServerScalarDeclaration>>();
      for (std::size_t i = 0; i < s.sqlServerScalarDeclarations->size(); ++i) {
        const auto &syntax = s.sqlServerScalarDeclarations->at(i);
        auto type = lowerTypeSpec(c, syntax.type);
        auto resolved = resolveDeclaredType(type, activeProfile(), TypeUse::Declaration);
        const auto base = type.name.size() == 1 ? asciiUpper(type.name.front()) : std::string{};
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, resolved.error);
        else if (base == "TEXT" || base == "NTEXT" || base == "IMAGE")
          c.report(DiagnosticCode::InvalidQueryShape, type.origin,
                   "SQL Server scalar variables cannot use TEXT, NTEXT or IMAGE");
        resolved.type.nullability = Nullability::Nullable;
        const auto object = catalog && resolved.type.family == TypeFamily::Unknown
            ? catalog->findSqlServerType(names, type.name) : std::nullopt;
        auto tableType = object ? object->sqlServerTableType : nullptr;
        if (tableType && s.arguments[i])
          c.report(DiagnosticCode::InvalidQueryShape, c.ast.expression(s.arguments[i]).range,
                   "a declared table variable cannot have a scalar initializer");
        if (tableType && (!type.arguments.empty() || !type.modifiers.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, "a table type takes no type arguments");
        declarations->push_back({{syntax.variable, std::make_shared<const SqlType>(std::move(resolved.type))},
                                 std::move(type), std::move(tableType)});
      }
      m.sqlServerScalarDeclarations = std::move(declarations);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.sqlServerScalarAssignment) {
      m.sqlServerScalarAssignment = lowerSqlServerAssignment(*s.sqlServerScalarAssignment);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (loweringDepth > 1)
      m.context.environment = SemanticEnvironment::Sql;
    m.distinct = s.distinct;
    m.couchbaseProjection = s.couchbaseProjection;
    m.couchbaseReturning = s.couchbaseReturning;
    m.catalogChecked = catalog && catalog->current() && !tiDbHistoricalRead(m.context.tiDbReadContext) &&
        !m.context.cockroachHistoricalRead;
    if (s.postgresPublication) {
      m.postgresPublication = lowerPgPublication(c, *s.postgresPublication, names, catalog,
          [&](const auto &predicateScope) { return run(predicateScope); });
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.spannerChangeStream) {
      m.spannerChangeStream = std::make_shared<const ModelSpannerStream>(
          lowerSpannerChangeStream(c, *s.spannerChangeStream, names, catalog));
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.postgresSubscription) {
      m.postgresSubscription = lowerPgSubscription(c, *s.postgresSubscription);
      m.transactionEffect = pgSubscriptionEffect(*m.postgresSubscription);
    }
    if (s.postgresReindex) {
      m.postgresReindex = lowerPgReindex(c, *s.postgresReindex, names, catalog);
      const auto &command = *m.postgresReindex;
      const auto target = command.target;
      m.transactionEffect = command.usesConcurrentRebuild() || command.partitionedTarget ||
          (target != PgReindexTarget::Index && target != PgReindexTarget::Table)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.postgresRepack) {
      m.postgresRepack = lowerPgRepack(c, *s.postgresRepack, names, catalog);
      const auto &command = *m.postgresRepack;
      m.transactionEffect = command.table.empty() || command.partitionedTarget || command.settings.analyze.value_or(false) ||
          command.settings.concurrently.value_or(false)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.postgresExtension) {
      const auto &syntax = *s.postgresExtension;
      auto edit = std::make_shared<ModelPgExtension>();
      edit->action = syntax.action;
      edit->dropBehavior = syntax.dropBehavior;
      edit->hasExistenceGuard = syntax.hasExistenceGuard;
      edit->cascade = syntax.cascade;
      edit->origin = syntax.origin;
      edit->version = syntax.version;
      for (const auto &name : syntax.names) edit->names.push_back(identifier(c, name));
      if (syntax.schema) edit->schema = identifier(c, *syntax.schema);
      if (syntax.member) {
        const auto &source = *syntax.member;
        auto &member = edit->member.emplace();
        member.kind = source.kind;
        member.origin = source.origin;
        member.name = qualified(c, source.name);
        if (source.accessMethod) member.accessMethod = identifier(c, *source.accessMethod);
        if (source.language) member.language = identifier(c, *source.language);
        if (source.sourceType) member.sourceType = lowerTypeSpec(c, *source.sourceType);
        if (source.targetType) member.targetType = lowerTypeSpec(c, *source.targetType);
        if (source.signature) {
          auto &arguments = member.signature.emplace().arguments;
          for (const auto &part : source.signature->arguments) {
            auto &argument = arguments.emplace_back();
            argument.mode = part.mode;
            if (part.name) argument.name = identifier(c, *part.name);
            argument.type = lowerTypeSpec(c, part.type);
          }
        }
      }
      m.postgresExtension = std::move(edit);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresExtension(c, m, catalog);
    }
    if (s.postgresPrivilege) {
      m.postgresPrivilege = lowerPostgresPrivilege(c, *s.postgresPrivilege);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresPrivilege(c, m, catalog);
    }
    if (s.oraclePrivilege) {
      m.oraclePrivilege = lowerOraclePrivilege(c, *s.oraclePrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateOraclePrivilege(c, m, catalog);
    }
    if (s.sqlServerPermission) {
      m.sqlServerPermission = lowerSqlServerPermissions(c, *s.sqlServerPermission);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPermissions(c, m, catalog);
    }
    if (s.mySqlPrivilege) {
      m.mySqlPrivilege = lowerMySqlPrivilege(c, *s.mySqlPrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateMySqlPrivilege(c, m, catalog);
    }
    if (s.mySqlAccount) {
      m.mySqlAccount = s.mySqlAccount;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.mySqlReplication) {
      m.mySqlReplication = s.mySqlReplication;
      if (s.mySqlReplication->action != MySqlReplicationAction::PurgeBinaryLogs)
        m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.tiDbRecovery) {
      using Action = TiDbRecoveryAction;
      const auto &syntax = *s.tiDbRecovery;
      auto &recovery = m.tiDbRecovery.emplace();
      recovery.action = syntax.action;
      recovery.historicalName = qualified(c, syntax.historicalName);
      if (syntax.newName) recovery.newName = identifier(c, *syntax.newName);
      recovery.job = syntax.job;
      recovery.origin = syntax.origin;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (m.catalogChecked && !recovery.historicalName.empty()) {
        auto destination = recovery.historicalName;
        if (recovery.newName) destination.back() = *recovery.newName;
        const auto origin = syntax.newName ? syntax.newName->range : syntax.historicalName.back().range;
        bool exists = false;
        if (recovery.action == Action::FlashbackDatabase) {
          const auto databases = catalog->listObjects(names, CatalogObjectKind::Database, 1024);
          exists = std::any_of(databases.begin(), databases.end(), [&](const auto &database) {
            return catalog->relationNameEquals(database.name, destination.back());
          });
        } else {
          exists = bool(catalog->findTable(names, destination));
        }
        if (exists)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "TiDB recovery destination already exists: " + destination.back());
      }
    }
    if (!outer.empty()) {
      m.scope.parent = outer.back().query->id;
      m.scope.parentTables = outer.back().visible;
    }
    struct RestoreNamespace {
      NameResolutionContext &names;
      std::optional<std::string> database,schema;
      ~RestoreNamespace() {
        if(database)names.database=std::move(*database);
        if(schema)names.schema=std::move(*schema);
      }
    } restoreNamespace{names, {}, {}};
    std::shared_ptr<ModelTrigger> trigger;
    Ctes derbyTriggerTables;
    std::string triggerSchema;
    if (s.trigger) {
      const auto &syntax = *s.trigger;
      trigger = std::make_shared<ModelTrigger>();
      trigger->name = qualified(c, syntax.name);
      trigger->target = qualified(c, syntax.target);
      trigger->targetOrigin = syntax.targetOrigin;
      trigger->event = syntax.event;
      trigger->timing = syntax.timing;
      trigger->drop = syntax.drop;
      trigger->temporary = syntax.temporary;
      trigger->ifGuard = syntax.ifGuard;
      trigger->explicitRow = syntax.explicitRow;
      trigger->compound = syntax.compound;
      trigger->order = syntax.order;
      trigger->definer = syntax.definer;
      if(syntax.relativeTrigger)trigger->relativeTrigger=identifier(c,*syntax.relativeTrigger);
      trigger->updateColumns = qualified(c, syntax.updateColumns);
      if (syntax.postgres)
        lowerPostgresTrigger(syntax, *trigger, s.range);
      if (!syntax.drop) {
        std::optional<TableDefinition> table;
        if(c.dialect==Dialect::SQLite) {
          const bool explicitSchema = trigger->name.size() == 2;
          const auto schema = explicitSchema ? trigger->name[0] : std::string("main");
          bool temp = syntax.temporary || asciiUpper(schema) == "TEMP" ||
              (!explicitSchema && trigger->target.size() == 2 && asciiUpper(trigger->target[0]) == "TEMP");
          if (syntax.temporary && trigger->name.size() == 2 && asciiUpper(trigger->name[0]) != "TEMP")
            c.report(DiagnosticCode::InvalidQueryShape, s.range, "SQLite TEMP trigger must be stored in the temp schema");
          auto lookup = names;
          if (!temp && (!names.schema.empty() || asciiUpper(schema) != "MAIN")) lookup.schema = schema;
          if (catalog && !explicitSchema && trigger->target.size() == 1) {
            table = catalog->findTable(lookup, {"temp", trigger->target.front()});
            temp |= table.has_value();
          }
          if (!table && catalog) table = catalog->findTable(lookup, trigger->target);
          if (!table && catalog && catalog->tableLookupComplete(lookup, trigger->target))
            c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin, "SQLite trigger target not found in the supplied catalog");
          if (table && ((table->kind == ObjectKind::View) != (syntax.timing == TriggerTiming::InsteadOf)))
            c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin, "SQLite views require INSTEAD OF triggers, and tables require BEFORE or AFTER");
          if (!temp) {
            if (trigger->target.size() == 2 && asciiUpper(schema) != asciiUpper(trigger->target[0]))
              c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin, "SQLite persistent trigger and its target must use the same schema");
            triggerSchema = schema;
            if (names.schema != lookup.schema) {
              restoreNamespace.schema = names.schema;
              m.context.schema = names.schema = lookup.schema;
            }
          }
        } else if (syntax.derby) {
          auto derby = std::make_shared<BasicDerbyTrigger<std::string>>();
          derby->db2SqlMode = syntax.derby->db2SqlMode;
          derby->explicitStatement = syntax.derby->explicitStatement;
          const auto triggerNameSchema = trigger->name.size() == 2 ? trigger->name.front() : names.schema;
          if (triggerNameSchema.rfind("SYS", 0) == 0)
            c.report(DiagnosticCode::InvalidQueryShape, s.range, "Derby triggers cannot use a system schema");
          if (catalog) table = catalog->findTable(names, trigger->target);
          if (!table && catalog && catalog->tableLookupComplete(names, trigger->target))
            c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin, "Derby trigger target was not found");
          const auto schema = table ? table->schema :
              trigger->target.size() > 1 ? trigger->target.front() : names.schema;
          if (schema == "SESSION" || (table && table->sessionTemporary))
            c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                     "Derby trigger targets cannot reference tables in SESSION");
          else if (table && table->kindKnown && table->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                     "Derby trigger subjects must be base tables");
          if (table && table->complete)
            for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
              if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                    return columnEquals(column.name, trigger->updateColumns[i]);
                  }))
                c.report(DiagnosticCode::UnknownColumn, syntax.updateColumns[i].range, "Derby UPDATE OF column was not found");
          std::set<std::string> updateColumns;
          for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
            if (!updateColumns.insert(trigger->updateColumns[i]).second)
              c.report(DiagnosticCode::DuplicateAlias, syntax.updateColumns[i].range, "duplicate Derby UPDATE OF column");
          std::array<bool, 2> seen{};
          for (const auto &transition : syntax.derby->transitions) {
            const auto alias = identifier(c, transition.name);
            if (seen[transition.oldValue])
              c.report(DiagnosticCode::DuplicateAlias, transition.origin, "duplicate Derby trigger transition");
            seen[transition.oldValue] = true;
            if (transition.table == trigger->explicitRow)
              c.report(DiagnosticCode::InvalidQueryShape, transition.origin,
                       "Derby row triggers use row transitions and statement triggers use table transitions");
            if ((transition.oldValue && trigger->event == TriggerEvent::Insert) ||
                (!transition.oldValue && trigger->event == TriggerEvent::Delete))
              c.report(DiagnosticCode::InvalidQueryShape, transition.origin, "Derby transition is unavailable for this trigger event");
            if (transition.table && trigger->timing == TriggerTiming::Before)
              c.report(DiagnosticCode::InvalidQueryShape, transition.origin, "Derby BEFORE triggers allow only row transitions");
            derby->transitions.push_back({alias, transition.oldValue, transition.table, transition.origin});
          }
          trigger->derby = std::move(derby);
        } else if (trigger->postgres) {
          if (catalog) table = catalog->findTable(names, trigger->target);
          if (!table && catalog && catalog->tableLookupComplete(names, trigger->target))
            c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin,
                     "PostgreSQL trigger target not found in the supplied catalog");
          if (table) {
            const bool view = table->kind == ObjectKind::View;
            const bool instead = trigger->timing == TriggerTiming::InsteadOf;
            if ((instead && !view) || (view && trigger->explicitRow && !instead) ||
                (view && trigger->postgres->constraint))
              c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                       "invalid trigger timing for the target relation");
            for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
              if (table->complete && std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                    return columnEquals(column.name, trigger->updateColumns[i]);
                  }))
                c.report(DiagnosticCode::UnknownColumn, syntax.updateColumns[i].range,
                         "trigger UPDATE OF column is absent from the target relation");
          }
        } else {
          const auto database=trigger->target.size()==2?trigger->target.front():
                              trigger->name.size()==2?trigger->name.front():names.database;
          auto lookup=names;
          lookup.database=database;
          lookup.schema=database;
          if(trigger->name.size()==2 && trigger->target.size()==2) {
            const auto equal=catalog?catalog->relationNameEquals(trigger->name[0],trigger->target[0]):
                                     trigger->name[0]==trigger->target[0];
            if(!equal)c.report(DiagnosticCode::InvalidQueryShape,syntax.targetOrigin,
                               "MySQL trigger and its subject table must belong to the same database");
          }
          if(catalog)table=catalog->findTable(lookup,trigger->target);
          if(!table && catalog && catalog->tableLookupComplete(lookup,trigger->target))
            c.report(DiagnosticCode::UnknownTable,syntax.targetOrigin,"MySQL trigger target not found in the supplied catalog");
          if(table && table->kind!=ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape,syntax.targetOrigin,"MySQL triggers require a permanent base table");
          if(!database.empty() && names.database!=database) {
            restoreNamespace.database=names.database;
            m.context.database=names.database=database;
          }
          if(!database.empty() && names.schema!=database) {
            restoreNamespace.schema=names.schema;
            m.context.schema=names.schema=database;
          }
        }
        auto definition = table ? std::make_shared<const TableDefinition>(*table) : nullptr;
        const auto addRow = [&](const std::string &label) {
          ModelTable row;
          row.name = {label};
          row.alias = label;
          row.pseudo = true;
          row.definition = definition;
          if (definition) chargeColumns(definition->columns.size());
          m.scope.tables.push_back({label, m.tables.size()});
          m.tables.push_back(std::move(row));
        };
        if (trigger->derby) {
          for (const auto &transition : trigger->derby->transitions) {
            if (!transition.oldValue &&
                std::any_of(trigger->derby->transitions.begin(), trigger->derby->transitions.end(), [&](const auto &other) {
                  return other.oldValue && other.name == transition.name;
                })) continue;
            if (!transition.table) {
              addRow(transition.name);
              m.tables.back().rowVersion = transition.oldValue ? DmlRowVersion::Old : DmlRowVersion::New;
              continue;
            }
            auto &scope = derbyTriggerTables.local[cteKey(transition.name)];
            scope.table = definition;
            scope.derbyTransition = true;
          }
        } else if (trigger->postgres) {
          const auto &events = trigger->postgres->events;
          if (trigger->explicitRow) {
            if (std::find(events.begin(), events.end(), TriggerEvent::Insert) == events.end()) addRow("old");
            if (std::find(events.begin(), events.end(), TriggerEvent::Delete) == events.end()) addRow("new");
          }
        } else {
          if (syntax.event != TriggerEvent::Insert) addRow("old");
          if (syntax.event != TriggerEvent::Delete) addRow("new");
        }
      }
      if (syntax.derby && !trigger->derby)
        trigger->derby = std::make_shared<const BasicDerbyTrigger<std::string>>();
      m.trigger = trigger;
      m.transactionEffect = c.dialect == Dialect::SQLite || c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::Derby
          ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    std::unordered_map<ExprId, ExprId> ids{{0, 0}};
    std::vector<ExprId> ordered;
    auto work = expressionInputs(s);
    while (!work.empty()) {
      auto id = work.back();
      work.pop_back();
      if (!id || !ids.emplace(id, 0).second)
        continue;
      ordered.push_back(id);
      if ((ordered.size() & 255u) == 0)
        checkStop(c);
      for (auto child : c.ast.expression(id).operands)
        work.push_back(child);
    }
    std::sort(ordered.begin(), ordered.end());
    // Resolving a named window adds forward AST edges to its later definition.
    // Lower every operand first while preserving source-ID order where
    // possible.
    std::vector<ExprId> topological;
    std::unordered_map<ExprId, unsigned char> visited;
    for (auto root : ordered) {
      std::vector<std::pair<ExprId, bool>> stack{{root, false}};
      while (!stack.empty()) {
        auto [id, exit] = stack.back();
        stack.pop_back();
        if (exit) {
          visited[id] = 2;
          topological.push_back(id);
          continue;
        }
        if (visited[id] == 2)
          continue;
        if (visited[id] == 1) {
          c.report(DiagnosticCode::InvalidQueryShape,
                   c.ast.expression(id).range, "cyclic expression dependency");
          throw CompilationAborted{};
        }
        visited[id] = 1;
        stack.push_back({id, true});
        const auto &operands = c.ast.expression(id).operands;
        for (auto it = operands.rbegin(); it != operands.rend(); ++it)
          if (*it)
            stack.push_back({*it, false});
        if ((visited.size() & 255u) == 0)
          checkStop(c);
      }
    }
    ordered = std::move(topological);
    PendingExpressions pendingQueries;
    std::map<std::vector<std::string>, std::optional<bool>> mariaDbSequenceTypes;
    std::unordered_set<ExprId> tableArguments;
    if (names.sqlServerTables) {
      const auto allowTableArgument = [&](ExprId id) {
        if (!id) return;
        if (c.ast.expression(id).kind == ExprKind::NamedArgument) id = c.ast.expression(id).operands.front();
        if (c.ast.expression(id).kind == ExprKind::OutputArgument) id = c.ast.expression(id).operands.front();
        const auto &value = c.ast.expression(id);
        if (value.kind == ExprKind::Parameter && sqlServerLocalTable(names, value.value))
          tableArguments.insert(id);
      };
      if (s.sqlServerExecute) {
        const auto first = s.sqlServerExecute->spExecuteSql ? std::min<std::size_t>(2, s.arguments.size()) : 0;
        for (std::size_t index = first; index < s.arguments.size(); ++index)
          allowTableArgument(s.arguments[index]);
      }
      for (const auto id : ordered) {
        const auto &expression = c.ast.expression(id);
        // A native SQL Server user-defined function is schema-qualified.
        if (expression.kind == ExprKind::Call && expression.name.size() > 1)
          for (const auto operand : expression.operands) allowTableArgument(operand);
      }
    }
    m.expressions.emplace_back();
    for (auto id : ordered) {
      if ((id & 255u) == 0)
        checkStop(c);
      const auto &e = c.ast.expression(id);
      ModelExpression out;
      out.exasolLocalAlias = e.exasolLocalAlias;
      out.kind = c.options.extension == SqlExtension::H2Oracle && e.kind == ExprKind::String && e.value.empty()
          ? ExprKind::Null : e.kind;
      if (e.kind == ExprKind::MySqlUserVariableAssignment) {
        const auto &assigned = c.ast.expression(e.operands.front());
        if (assigned.kind == ExprKind::Row)
          c.report(DiagnosticCode::InvalidQueryShape, assigned.range, "a user variable assignment requires one value");
        if (s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::Index))
          c.report(DiagnosticCode::InvalidQueryShape, e.range,
                   "a stored MySQL table or index expression cannot assign a user variable");
        if (mysqlExpressionWrites.size() < 2048 && mysqlWrittenNames.insert(e.value).second)
          mysqlExpressionWrites.push_back({e.value, e.range});
      }
      out.interval=e.interval;
      if (e.castType) out.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c,*e.castType));
      if (catalog && out.kind == ExprKind::Cast && out.castType &&
          hasFeatureGrammar(activeProfile(), SqlFeature::PostgresUserTypes)) {
        const auto resolved = resolveDeclaredType(*out.castType, activeProfile(), TypeUse::Cast);
        if (!resolved.type.opaqueName.empty())
          if (const auto object = catalog->findPostgresType(names, resolved.type.opaqueName);
              object && object->postgresType) {
              setPostgresComposite(out, object->postgresType->composite, resolved.type);
              const auto &input = c.ast.expression(e.operands.front());
              if (!out.castType->arrayDimensions && object->postgresType->enumeration && input.kind == ExprKind::String &&
                  !object->postgresType->enumValues.count(input.value))
                c.report(DiagnosticCode::InvalidQueryShape, input.range, "value is not a label of " + object->name);
              if (out.postgresCompositeResult && !out.postgresCompositeArray && input.kind == ExprKind::Row &&
                  input.operands.size() != out.postgresCompositeResult->columns.size())
                c.report(DiagnosticCode::InvalidQueryShape, input.range, "row width does not match composite type " + object->name);
          }
      }
      out.origin = e.range;
      out.value = e.value;
      out.openGaussIncomingValue = e.openGaussIncomingValue;
      out.h2IncomingValue = e.h2IncomingValue;
      out.mySqlLiteralIntroducer = e.mySqlLiteralIntroducer;
      out.firebirdLiteralCharset = e.firebirdLiteralCharset;
      if (e.oracleSequenceDatabaseLink)
        out.oracleSequenceDatabaseLink = std::make_shared<const std::vector<std::string>>(qualified(c, *e.oracleSequenceDatabaseLink));
      if (e.duckDbLambdaBodyName)
        for (const auto &part : e.name) out.name.push_back(c.ast.identifier(part.identifier));
      else out.name = qualified(c, e.name);
      if (c.dialect == Dialect::Trino &&
          ((e.kind == ExprKind::Name && e.name.size() > 1) || e.kind == ExprKind::TrinoRowField)) {
        auto ranges = std::make_shared<std::vector<SourceRange>>();
        ranges->reserve(e.name.size());
        for (const auto &part : e.name) ranges->push_back(part.range);
        out.trinoNameRanges = std::move(ranges);
      }
      const auto &redshift = m.context.redshiftSuperSettings;
      if (redshift && e.kind == ExprKind::Name && e.name.size() > 1 && redshift->caseSensitiveAttributes) {
        auto sourcePath = std::make_shared<std::vector<std::string>>();
        for (const auto &part : e.name) sourcePath->push_back(c.ast.identifier(part.identifier));
        out.redshiftSourcePath = std::move(sourcePath);
      }
      if (redshift && e.kind == ExprKind::String && e.name.size() == 1) {
        const bool preserve = e.name.front().quoted ? redshift->caseSensitiveIdentifiers : redshift->caseSensitiveAttributes;
        out.value = canonicalIdentifier(c.dialect, std::move(out.value), preserve);
        out.name.clear();
      }
      if (out.kind == ExprKind::SequenceValue && c.dialect == Dialect::MariaDB && catalog && c.options.mariaDbAtLeast(11, 5)) {
        std::optional<bool> storageUnsigned;
        if (const auto found = mariaDbSequenceTypes.find(out.name); found != mariaDbSequenceTypes.end()) {
          storageUnsigned = found->second;
        } else {
          if (const auto storage = catalog->findMariaDbSequenceType(m.context, out.name);
              storage && storage->family == TypeFamily::Integer)
            storageUnsigned = storage->unsignedInteger;
          if (mariaDbSequenceTypes.size() < 128) mariaDbSequenceTypes.emplace(out.name, storageUnsigned);
        }
        if (storageUnsigned)
          try {
            out.sqlType = c.model.types.intern(mariaDbSequenceResultType(c.options, storageUnsigned),
                                               c.options.limits.types);
          } catch (const std::length_error &error) {
            limit(error.what());
          }
      }
      for (const auto &part : e.name)
        out.nameQuoted.push_back(part.quoted);
      if (c.dialect == Dialect::H2) {
        const bool explicitSequence = out.kind == ExprKind::SequenceValue;
        const bool qualifiedSequence = supportsH2ModeFeature(c.options.extension, H2ModeFeature::SequencePseudoColumn) &&
            out.kind == ExprKind::Name && out.name.size() >= 2 && out.name.size() <= 3 &&
            !out.nameQuoted.back() && (out.name.back() == "NEXTVAL" || out.name.back() == "CURRVAL");
        if (explicitSequence || qualifiedSequence)
          if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
            auto name = out.name;
            if (qualifiedSequence) name.pop_back();
            const auto sequence = script->findH2Sequence(names, name);
            if (sequence.type) {
              if (qualifiedSequence) {
                out.value = std::move(out.name.back());
                out.name.pop_back();
                out.nameQuoted.pop_back();
                out.kind = ExprKind::SequenceValue;
              }
              try {
                out.sqlType = c.model.types.intern(*sequence.type, c.options.limits.types);
              } catch (const std::length_error &error) {
                limit(error.what());
              }
            } else if (explicitSequence && sequence.dropped) {
              c.report(DiagnosticCode::InvalidQueryShape, out.origin, "H2 sequence is absent from the script catalog");
            }
          }
      }
      if (c.dialect == Dialect::SQLServer && e.kind == ExprKind::String) {
        const auto raw = c.source.slice(e.range);
        out.unicodeString =
            !raw.empty() && (raw.front() == 'N' || raw.front() == 'n');
      }
      out.distinct = e.distinct;
      out.window = e.window;
      out.windowNullTreatment = e.windowNullTreatment;
      out.windowValuePosition = e.windowValuePosition;
      out.windowSource = e.windowSource;
      out.implicitCaseElse=e.kind==ExprKind::Case && !e.explicitElse;
      out.withinGroup = e.withinGroup;
      out.jsonConstructor = e.jsonConstructor;
      out.oracleListAgg = e.oracleListAgg;
      out.mysqlGroupConcat = e.mysqlGroupConcat;
      out.aggregateInputOrder = e.aggregateInputOrder;
      out.mySqlJsonValue = e.mySqlJsonValue;
      out.sqlServerFullText = e.sqlServerFullText;
      out.mySqlFullText = e.mySqlFullText;
      out.postgresJsonPredicate = e.postgresJsonPredicate;
      if (e.postgresJson) {
        const auto &source = *e.postgresJson;
        BasicPostgresJsonCall<std::string> syntax;
        syntax.function = source.function;
        syntax.inputFormat = source.inputFormat;
        syntax.outputFormat = source.outputFormat;
        syntax.wrapper = source.wrapper;
        syntax.quotes = source.quotes;
        syntax.onEmpty = source.onEmpty;
        syntax.onError = source.onError;
        for (const auto &argument : source.passing)
          syntax.passing.push_back({identifier(c, argument.name), argument.format});
        out.postgresJson = std::make_shared<const BasicPostgresJsonCall<std::string>>(std::move(syntax));
      }
      for (auto operand : e.operands)
        out.operands.push_back(ids.at(operand));
      if (e.duckDbColumns) {
        DuckDbColumnSelection<ModelProjection> selector;
        selector.kind = e.duckDbColumns->kind;
        selector.literals = e.duckDbColumns->literals;
        selector.qualifierSpelling = e.duckDbColumns->qualifierSpelling;
        if (e.duckDbColumns->wildcard)
          selector.wildcard = std::make_shared<const ModelProjection>(
              lowerProjection(*e.duckDbColumns->wildcard, ids));
        out.duckDbColumns = std::make_shared<const DuckDbColumnSelection<ModelProjection>>(std::move(selector));
      }
      if (e.duckDbLambda) {
        std::vector<DuckDbLambdaParameter<std::string>> parameters;
        for (const auto &parameter : *e.duckDbLambda)
          parameters.push_back({c.ast.identifier(parameter.name.identifier), parameter.symbol});
        out.duckDbLambda = std::make_shared<const decltype(parameters)>(std::move(parameters));
      }
      out.duckDbLambdaSymbol = e.duckDbLambdaSymbol;
      out.oracleAssociativeIteration = e.oracleAssociativeIteration;
      out.oracleIteratorCursor = e.oracleIteratorCursor;
      if (out.oracleIteratorCursor) out.oracleIteratorRow = out.oracleIteratorCursor->row;
      out.oracleIteratorSymbol = e.oracleIteratorSymbol;
      out.informixLocation = lowerInformixLocation(e.informixLocation);
      out.type = literalType(out);
      if (c.options.extension == SqlExtension::EdbAdvancedServer && s.hierarchy && s.hierarchy->connectBy &&
          out.kind == ExprKind::Name && out.name.size() == 1 && !out.nameQuoted.front() && out.name.front() == "level") {
        out.kind = ExprKind::HierarchyValue;
        out.value = "LEVEL";
        out.name.clear();
        out.nameQuoted.clear();
        out.type = ValueType::Integer;
      }
      if (s.mySqlQueryGroup && out.kind == ExprKind::Name && out.name.size() > 1)
        c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                 "outer ORDER BY cannot use a table qualifier from the parenthesized query");
      if (const auto newRow = mySqlTransitionRow(m.context, out)) {
        const auto &rows = *m.context.mySqlTriggerRows;
        out.localSymbol = *newRow ? rows.newSymbol : rows.oldSymbol;
        out.localRecordMember = true;
        out.localRecordMembers = 1;
        out.localRecord = rows.definition;
        if (!out.localSymbol) {
          c.report(DiagnosticCode::InvalidQueryShape, e.name.front().range,
                   *newRow ? "this trigger event has no NEW row" : "this trigger event has no OLD row");
        } else if (rows.definition) {
          const auto field = asciiUpper(out.name.back());
          const auto &columns = rows.definition->columns;
          const auto found = std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
            return asciiUpper(column.name) == field;
          });
          if (found != columns.end()) {
            out.name.back() = found->name;
            out.type = found->type;
          } else if (rows.definition->complete) {
            c.report(DiagnosticCode::UnknownColumn, e.name.back().range,
                     "column not found in MySQL trigger row: " + out.name.back());
          }
        }
      } else if (!out.duckDbLambdaSymbol && !out.oracleIteratorSymbol &&
                 (out.kind == ExprKind::Name || out.kind == ExprKind::Parameter ||
          (c.dialect == Dialect::SqlAnywhere && out.kind == ExprKind::Variable) ||
          (c.dialect == Dialect::PostgreSQL && out.kind == ExprKind::Star && !out.name.empty()))) {
        const bool firebirdPsql = c.dialect == Dialect::Firebird && c.names.firebirdPsql;
        const bool damengTriggerField = c.options.extension == SqlExtension::Dameng &&
            m.context.damengTrigger != DamengTriggerContext::None &&
            out.kind == ExprKind::Parameter && out.name.size() == 2;
        const bool firebirdSqlColumn = firebirdPsql && out.kind == ExprKind::Name &&
            m.context.environment == SemanticEnvironment::Sql;
        auto spelling = out.kind == ExprKind::Parameter && !firebirdPsql && !damengTriggerField
                            ? std::vector<std::string>{out.value}
                            : out.name;
        spelling = canonicalLocalName(std::move(spelling), activeProfile());
        if (!firebirdSqlColumn && out.kind != ExprKind::Star)
          if (const auto *local = localBinding(spelling)) {
            out.localSymbol = local->symbol;
            out.type = local->type;
            out.oracleCollectionValue = local->oracleCollection;
          }
        if (!out.localSymbol && spelling.size() > 1 && c.dialect == Dialect::Oracle) {
          for (std::size_t base = std::min<std::size_t>(2, spelling.size() - 1); base > 0; --base) {
            const std::vector<std::string> prefix(spelling.begin(), spelling.begin() + base);
            const auto *record = localBinding(prefix, true);
            if (!record) continue;
            const auto field = findProceduralRecordField(record->recordDefinition,
                                                          spelling.begin() + base, spelling.end());
            out.localRecord = field.owner;
            if (!field.missing) {
              out.localSymbol = record->symbol;
              out.localRecordMember = true;
              out.localRecordMembers = static_cast<std::uint8_t>(spelling.size() - base);
              out.type = field.column ? field.column->type : ValueType::Unknown;
              if (field.column) out.oracleCollectionValue = field.column->oracleCollection;
            }
            break;
          }
        } else if (!out.localSymbol && spelling.size() > 1) {
          const auto field = spelling.back();
          spelling.pop_back();
          if (const auto *record = localBinding(spelling, true)) {
            out.localRecord = record->recordDefinition;
            const auto *definition = out.localRecord.get();
            const ColumnDefinition *column = nullptr;
            if (definition && out.kind != ExprKind::Star) {
              const bool mariaDb = c.dialect == Dialect::MariaDB;
              const auto expected = mariaDb ? asciiUpper(field) : field;
              for (const auto &candidate : definition->columns)
                if (mariaDb ? asciiUpper(candidate.name) == expected : candidate.name == expected) {
                  column = &candidate;
                  break;
                }
              if (column && c.dialect == Dialect::MariaDB) out.name.back() = column->name;
            }
            if (column || out.kind == ExprKind::Star || !definition || !definition->complete) {
              out.localSymbol = record->symbol;
              out.localRecordMember = true;
              out.type = column ? column->type : ValueType::Unknown;
            }
          }
        }
        if (damengTriggerField && !out.localSymbol)
          c.report(DiagnosticCode::UnknownColumn, out.localRecord ? e.name.back().range : e.name.front().range,
                   out.localRecord ? "field not found in trigger row: " + out.name.back()
                                   : "unavailable trigger row: " + out.name.front());
      }
      if (out.kind == ExprKind::Name && !out.localSymbol && out.name.size() == 1 && m.context.mySqlTriggerRows &&
          featureStatus(c.dialect, c.options, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
        const auto predicate = asciiUpper(out.name.front());
        for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
          if (predicate != mariaDbTriggerPredicateName(event)) continue;
          if (!(m.context.mySqlTriggerRows->events & triggerEventBit(event)))
            c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                     predicate + " requires a corresponding event in this trigger definition");
          out.kind = ExprKind::MariaDbTriggerPredicate;
          out.value = predicate;
          out.name.clear();
          out.nameQuoted.clear();
          out.type = ValueType::Boolean;
          break;
        }
      }
      if (c.dialect == Dialect::Ydb && out.kind == ExprKind::Parameter) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto *type = script ? script->ydbParameterType(out.value) : nullptr;
        if (type) {
          out.sqlType = c.model.types.intern(*type);
          out.type = valueCategory(*type);
        } else
          c.report(DiagnosticCode::UnknownParameter, out.origin, "undeclared YDB query parameter: " + out.value);
      }
      if (c.dialect == Dialect::SQLServer && out.kind == ExprKind::Parameter && !out.localSymbol &&
          !out.value.empty() && out.value.front() == '@' && !tableArguments.count(id)) {
        if (sqlServerLocalTable(names, out.value))
          c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                   "table variable cannot be used as a scalar expression: " + out.value);
        else
          out.sqlServerScalar = resolveSqlServerScalar(out.value, out.origin);
      }
      if (c.dialect == Dialect::Oracle && out.kind == ExprKind::Name && !out.localSymbol && !out.oracleIteratorSymbol &&
          c.names.environment != SemanticEnvironment::Sql &&
          std::any_of(c.names.routines.begin(), c.names.routines.end(), [&](const auto &candidate) {
            return !candidate.procedure && !candidate.oracleRecordType &&
                oracleLocalRoutineMatches(candidate, out.name);
          }))
        out.kind = ExprKind::Call;
      if (e.kind == ExprKind::Case && !e.explicitElse) {
        ModelExpression null;
        null.kind = ExprKind::Null;
        null.type = ValueType::Null;
        null.origin = {e.range.end, e.range.end};
        out.operands.push_back(static_cast<ExprId>(m.expressions.size()));
        m.expressions.push_back(std::move(null));
      }
      ids[id] = static_cast<ExprId>(m.expressions.size());
      if (e.query)
        pendingQueries.queries[ids[id]] = e.query;
      if (c.dialect == Dialect::SQLServer) {
        if (out.kind == ExprKind::Call && (e.name.size() == 2 || e.name.size() == 3))
          pendingQueries.sqlServerReceivers.emplace(ids[id],
              SourceRange{e.range.begin, e.name[e.name.size() - 2].range.end});
        prepareSqlServerMethodType(m, out);
      }
      m.expressions.push_back(std::move(out));
    }
    m.sqlAnywhereStartAt = ids.at(s.sqlAnywhereStartAt);
    m.cubridOrderFilter = ids.at(s.cubridOrderFilter);
    if (s.cubridIndexHints) {
      auto &hints = m.cubridIndexHints.emplace();
      hints.origin = s.cubridIndexHints->origin;
      hints.mode = s.cubridIndexHints->mode;
      for (const auto &index : s.cubridIndexHints->indexes) {
        auto limit = index.keyLimit;
        limit.count = ids.at(limit.count);
        limit.offset = ids.at(limit.offset);
        hints.indexes.push_back({qualified(c, index.name), index.disposition, limit, index.origin});
      }
    }
    const auto lowerOrder = [&](OrderItem order) {
      order.expression = ids.at(order.expression);
      if (order.clickHouseFill) {
        auto fill = std::make_shared<ClickHouseOrderFill>(*order.clickHouseFill);
        fill->from = ids.at(fill->from);
        fill->to = ids.at(fill->to);
        fill->step = ids.at(fill->step);
        fill->staleness = ids.at(fill->staleness);
        order.clickHouseFill = std::move(fill);
      }
      return order;
    };
    if (s.clickHouseInterpolation) {
      auto interpolation = std::make_shared<ClickHouseInterpolation>(*s.clickHouseInterpolation);
      for (auto &item : interpolation->items) {
        item.target = ids.at(item.target);
        item.expression = ids.at(item.expression);
      }
      m.clickHouseInterpolation = std::move(interpolation);
    }
    const auto bindFill = [&](const Visible &scope, const Frames &frames,
                              const std::shared_ptr<const Shape> &shape) {
      const auto bindOperand = [&](ExprId id) {
        bind(m, id, scope, true, ctes, frames, pendingQueries, shape, 1, false, true);
      };
      for (const auto &order : m.orderBy)
        if (const auto &fill = order.clickHouseFill)
          for (const auto id : {fill->from, fill->to, fill->step, fill->staleness})
            bindOperand(id);
      if (m.clickHouseInterpolation)
        for (const auto &item : m.clickHouseInterpolation->items) {
          bindOperand(item.target);
          bindOperand(item.expression);
        }
    };
    if(s.package)lowerPackage(m,*s.package,ids);
    if (s.sqlServerOutput) {
      m.sqlServerOutput = s.sqlServerOutput;
      auto &output = *m.sqlServerOutput;
      output.rowName = ids.at(output.rowName);
      output.rootName = ids.at(output.rootName);
      output.schemaNamespace = ids.at(output.schemaNamespace);
      using Mode = SqlServerOutputMode;
      if (c.options.extension == SqlExtension::FabricWarehouse && isSqlServerJsonOutput(output.mode) && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "Fabric Warehouse FOR JSON must be the outermost query operator");
      if (output.mode == Mode::Browse && (s.setOperation || loweringDepth > 1))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR BROWSE requires a top-level SELECT without a set operator");
      if (output.mode != Mode::Browse && s.setOperation && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "use a wrapping SELECT to serialize a nested SQL Server set operation");
      if (output.mode == Mode::JsonAuto && !s.setOperation && s.tables.empty())
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR JSON AUTO requires at least one table in FROM");
      if (output.elements != XmlElementPolicy::None && output.mode == Mode::XmlExplicit)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin, "FOR XML EXPLICIT does not use the ELEMENTS directive");
      if ((output.xmlSchema && output.mode != Mode::XmlAuto && output.mode != Mode::XmlRaw) ||
          (output.xmlData && output.mode == Mode::XmlPath) || (output.xmlData && output.xmlSchema))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "XML output schema directives are incompatible with this mode or each other");
    }
    for (const auto &p : s.projections) {
      const auto expression=ids.at(p.expression);
      auto alias = p.alias ? (c.options.extension == SqlExtension::DuckDb
          ? c.ast.identifier(p.alias->identifier) : identifier(c, *p.alias)) : std::string{};
      if (!p.alias && c.dialect == Dialect::PostgreSQL) {
        auto field=expression;
        bool collated = false;
        while (m.expressions.at(field).kind == ExprKind::Subscript ||
               m.expressions.at(field).kind == ExprKind::Collate) {
          collated = collated || m.expressions.at(field).kind == ExprKind::Collate;
          field = m.expressions.at(field).operands.front();
        }
        const auto &base=m.expressions.at(field);
        if (collated && base.kind == ExprKind::Call && !base.name.empty()) alias = base.name.back();
        else if (base.kind == ExprKind::AtTimeZone && c.options.extension != SqlExtension::DuckDb) alias = "timezone";
        else if (base.kind==ExprKind::ArrayConstructor) alias="array";
        else if (field!=expression && base.kind==ExprKind::Name && !base.name.empty()) alias=base.name.back();
        else if (field==expression && base.kind==ExprKind::Call &&
                 !base.name.empty() && base.name.back()=="generate_series") alias=base.name.back();
      }
      auto projection = lowerProjection(p, ids);
      projection.alias = std::move(alias);
      projection.implicitAlias = !p.alias && !projection.alias.empty();
      if (p.sqlServerAssignment) projection.sqlServerAssignment = lowerSqlServerAssignment(*p.sqlServerAssignment);
      m.projections.push_back(std::move(projection));
    }
    if (m.sqlServerAssignsFromSelect()) {
      const auto origin = m.projections.front().sqlServerAssignment->variable.origin;
      if (loweringDepth != 1 || s.setOperation || s.target || s.sqlServerOutput)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "SQL Server variable assignments require a standalone SELECT without a set operation, INTO or FOR output");
      std::unordered_set<std::string> written;
      for (const auto &projection : m.projections) {
        const auto &variable = projection.sqlServerAssignment->variable;
        if (!written.insert(scalarNameKey(variable.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                   "SQL Server SELECT assigns the same variable more than once: " + variable.name);
      }
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    std::unordered_set<std::string> localCtes;
    if (!s.ctes.empty()) ctes.local.reserve(s.ctes.size());
    if (s.recursiveWith)
      for (const auto &syntax : s.ctes)
        ctes.local[cteKey(identifier(c, syntax.name))] = {};
    m.ctes.resize(s.ctes.size());
    for (const auto index : cteDependencyOrder(s)) {
      const auto &syntax = s.ctes[index];
      ModelSelect::CTE out;
      out.name = identifier(c, syntax.name);
      out.materialization = syntax.materialization;
      const auto key = cteKey(out.name);
      if (!localCtes.insert(key).second)
        c.report(DiagnosticCode::DuplicateAlias, syntax.range,
                 "duplicate CTE name: " + out.name);
      const auto &body=c.ast.query(syntax.query);
      const bool writes=body.kind!=StatementKind::Select;
      if (writes && loweringDepth != 1 && !commandBody)
        c.report(DiagnosticCode::InvalidQueryShape,syntax.range,
                 "a data-modifying CTE must belong to a top-level statement");
      const bool fabric = c.options.extension == SqlExtension::FabricWarehouse;
      if (fabric) fabricCteDefinitions.push_back(key);
      out.query = run(body, ctes, outer,
                      s.recursiveWith ? &syntax : nullptr);
      if (fabric) fabricCteDefinitions.pop_back();
      const auto &lowered=c.model.queries[out.query-1];
      const bool returns=!writes || !lowered.returning.empty();
      auto definition = output(lowered);
      deduplicateDuckDbColumns(definition);
      definition.name = out.name;
      if (!syntax.columns.empty()) {
        if (syntax.columns.size() > c.options.limits.columnsPerQuery)
          limit("CTE column count limit exceeded");
        chargeColumns(syntax.columns.size());
        if (definition.arityKnown &&
            (definition.columns.size() < syntax.columns.size() ||
             (c.dialect != Dialect::PostgreSQL && definition.columns.size() != syntax.columns.size())))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.range,
                   "CTE column list does not match query output count");
        for (const auto &name : syntax.columns) out.columns.push_back(identifier(c, name));
        assignCteColumns(definition, out.columns, syntax.range);
      }
      applySqliteBooleanOutputNames(definition);
      if (syntax.search || syntax.cycle) bindCteTraversal(syntax, m, out, definition, ids);
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      ctes.local[key] = {out.query, out.definition, 0, 0, out.materialization, returns};
      m.ctes[index] = std::move(out);
    }
    if (s.setOperation) {
      if (m.derbyCursor && m.derbyCursor->mode == DerbyCursorMode::Update)
        c.report(DiagnosticCode::InvalidQueryShape, m.derbyCursor->origin,
                 "Derby FOR UPDATE requires a simple SELECT over one base table");
      auto set = *s.setOperation;
      const auto leftBegin = c.model.queries.size();
      const auto beforeOperands = ctes.mySqlWithClauses;
      set.left = run(c.ast.query(set.left), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes = ctes.mySqlWithClauses != beforeOperands;
      auto definition = output(c.model.queries.at(set.left - 1));
      const bool recursiveCandidate = recursiveCte && s.ctes.empty() && set.kind == SetKind::Union;
      if (recursiveCandidate) {
        const auto name = identifier(c, recursiveCte->name);
        if (s.limit.count && hasFeatureGrammar(activeProfile(), SqlFeature::BoundedRecursiveUnion)) {
          for (auto i = leftBegin; i < c.model.queries.size(); ++i) {
            checkStop(c);
            for (const auto &table : c.model.queries[i].tables)
              if (!table.query && !table.pseudo && table.name.size() == 1 && relationEquals(table.name.front(), name))
                c.report(DiagnosticCode::UnsupportedSyntax, table.sourceNameOrigin,
                         "bounded recursive CTE currently requires a single recursive member");
          }
        }
        auto working = definition;
        working.name = name;
        if (!recursiveCte->columns.empty()) {
          if (recursiveCte->columns.size() > c.options.limits.columnsPerQuery)
            limit("recursive CTE column count limit exceeded");
          chargeColumns(recursiveCte->columns.size());
          std::vector<std::string> names;
          for (const auto &column : recursiveCte->columns)
            names.push_back(identifier(c, column));
          assignCteColumns(working, names, recursiveCte->range);
        }
        applySqliteBooleanOutputNames(working);
        const auto member = static_cast<QueryId>(c.model.queries.size() + 1);
        ctes.local[cteKey(name)] = {set.left, std::make_shared<const TableDefinition>(std::move(working)), m.id, member};
      }
      set.right = run(c.ast.query(set.right), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes |= ctes.mySqlWithClauses != beforeOperands &&
          (!s.orderBy.empty() || s.limit.count || s.limit.offset);
      const auto &member = c.model.queries.at(set.right - 1);
      if (c.dialect == Dialect::MySQL && member.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      const auto right = output(member);
      if (recursiveCandidate && validateRecursiveMember(s, member, m.id)) {
        set.recursive = true;
        if (!definition.arityKnown || (!definition.complete && recursiveCte->columns.empty()))
          c.report(DiagnosticCode::UnsupportedSyntax, s.range,
                   "recursive CTE seed output needs a known shape and named columns");
      }
      m.setOperation = set;
      const auto &seed = c.model.queries.at(set.left - 1);
      if (seed.googleSqlValueTable && member.googleSqlValueTable) {
        auto valueTable = std::make_shared<ModelGoogleSqlValueTable>();
        valueTable->syntax = seed.googleSqlValueTable->syntax;
        valueTable->arityKnown = seed.googleSqlValueTable->arityKnown && member.googleSqlValueTable->arityKnown;
        m.googleSqlValueTable = std::move(valueTable);
      } else if (seed.googleSqlValueTable || member.googleSqlValueTable) {
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "GoogleSQL set operands must agree on whether they produce value tables");
      }
      if (!m.googleSqlValueTable && definition.arityKnown && right.arityKnown &&
          definition.columns.size() != right.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "set operands must return the same number of columns");
      definition.arityKnown &= right.arityKnown;
      definition.complete &= definition.arityKnown;
      for (std::size_t i = 0;
           i < definition.columns.size() && i < right.columns.size(); ++i) {
        auto &a = definition.columns[i].type;
        const auto b = right.columns[i].type;
        if (set.recursive)
          continue; // Recursive columns use the seed descriptor; exact type checks run after binding.
        if (a == ValueType::Null)
          a = b;
        else if (b != ValueType::Null && a != b)
          a = (a == ValueType::Integer && b == ValueType::Decimal) ||
                      (a == ValueType::Decimal && b == ValueType::Integer)
                  ? ValueType::Decimal
                  : ValueType::Unknown;
      }
      ModelTable result;
      result.name = {"__set_result"};
      result.alias = "__set_result";
      result.query = set.left;
      result.pseudo = true;
      definition.name = "__set_result";
      result.definition = std::make_shared<const TableDefinition>(definition);
      m.tables.push_back(result);
      m.scope.tables.push_back({result.alias, 0});
      for (std::size_t i = 0; i < definition.columns.size(); ++i) {
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.range;
        column.name = {definition.columns[i].name};
        column.type = definition.columns[i].type;
        column.binding = ColumnBinding{0, i, m.id};
        auto id = ExprId(m.expressions.size());
        m.expressions.push_back(std::move(column));
        m.projections.push_back({id, definition.columns[i].name});
      }
      const auto shape = shapeForTables(m, {0});
      queryShapes[m.id] = shape;
      for (const auto &sourceOrder : s.orderBy) {
        const auto order = lowerOrder(sourceOrder);
        m.orderBy.push_back(order);
        auto &expression = m.expressions.at(order.expression);
        if (expression.kind == ExprKind::Name && expression.name.size() != 1)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "set ORDER BY cannot use an operand table qualifier");
        else if (expression.kind == ExprKind::Number) {
          bool valid = false;
          try {
            auto n = std::stoull(expression.value);
            valid = expression.value.find_first_not_of("0123456789") ==
                        std::string::npos &&
                    n > 0 &&
                    (!definition.arityKnown || n <= definition.columns.size());
            if (valid && definition.arityKnown)
              expression.outputColumn = std::size_t(n - 1);
          } catch (...) {
          }
          if (!valid)
            c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                     "set ORDER BY position is outside the output column list");
        } else if (expression.kind != ExprKind::Name &&
                   !(isMySqlDialect(c.dialect)))
          c.report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                   "set ORDER BY in this baseline accepts output names or "
                   "column positions");
        else
          bind(m, order.expression, {0}, true, ctes, {}, pendingQueries, shape);
      }
      bindFill({0}, {}, shape);
      bind(m, m.cubridOrderFilter, {0}, true, ctes, {}, pendingQueries, shape);
      m.limit = ids.at(s.limit.count);
      m.offset = ids.at(s.limit.offset);
      m.limitSyntax = s.limit.syntax;
      m.limitWithTies = s.limit.withTies;
      m.limitUnit = s.limit.unit;
      if (s.limit.rowNumberRange) {
        const auto &range = *s.limit.rowNumberRange;
        m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
        for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
          bind(m, endpoint, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      bind(m, m.limit, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      const auto id = m.id;
      inferModelTypes(m, {c.dialect, c.options.extension});
      c.model.queries[id - 1] = std::move(m);
      bindingOrder.push_back(id);
      return id;
    }
    auto tables = s.tables;
    std::size_t tableOffset = 0;
    if (s.tiDbIndexAdvisor) {
      auto command = std::make_shared<TiDbIndexAdvisor>(*s.tiDbIndexAdvisor);
      command->queryText = ids.at(command->queryText);
      m.tiDbIndexAdvisor = std::move(command);
    }
    if (s.prepared) {
      auto &prepared = m.prepared.emplace();
      prepared.action = s.prepared->action;
      prepared.all = s.prepared->all;
      const bool immediate = prepared.action == PreparedAction::ExecuteImmediate;
      if (!prepared.all && !immediate) prepared.name = identifier(c, s.prepared->name);
      prepared.parameterCount = s.prepared->parameterCount;
      for (const auto &type : s.prepared->parameterTypes)
        prepared.parameterTypes.push_back(lowerTypeSpec(c, type));
      prepared.source = ids.at(s.prepared->source);
      if (c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::Trino) prepared.preservesHandles = true;
      if (immediate) {
        const auto &payload = m.expressions.at(prepared.source);
        if (const auto checked = analyzeTrinoImmediate(c, payload)) {
          prepared.parameterCount = checked->argumentCount;
          prepared.preservesHandles = checked->preservesScope;
          if (*prepared.parameterCount != s.prepared->arguments.size())
            c.report(DiagnosticCode::InvalidQueryShape, payload.origin,
                     "EXECUTE IMMEDIATE USING argument count does not match the SQL literal");
        }
      } else if (prepared.source) {
        inspectPreparedSource(c, m.expressions.at(prepared.source), prepared);
      }
      for (auto argument : s.prepared->arguments) {
        prepared.arguments.push_back(ids.at(argument));
        if (c.dialect != Dialect::Trino) continue;
        if (const auto range = trinoColumnOrQuery(c, argument))
          c.report(DiagnosticCode::InvalidQueryShape, *range,
                   "Trino EXECUTE USING requires expressions without column references or subqueries");
      }
      if (prepared.action == PreparedAction::Execute || immediate)
        m.transactionEffect = TransactionEffect::Dynamic;
    }
    if (s.target && !s.druidIngestion) {
      const auto targetName = qualified(c, s.target->name);
      for (std::size_t i = 0; i < tables.size(); ++i) {
        const auto tableName = qualified(c, tables[i].name);
        const auto symbol =
            tables[i].alias
                ? identifier(c, *tables[i].alias)
                : (!tableName.empty() ? tableName.back() : std::string{});
        if ((s.targetInTables || (c.dialect == Dialect::SQLServer &&
                                  s.kind != StatementKind::Merge)) &&
            ((tableName == targetName && !(isMySqlDialect(c.dialect) &&
                 s.kind==StatementKind::Delete && tables[i].alias)) ||
             (targetName.size() == 1 && symbol == targetName.back()))) {
          m.targetTable = i;
          break;
        }
      }
      if (s.targetInTables && !m.targetTable)
        c.report(DiagnosticCode::UnknownTable, s.target->range,
                 "DML target is not present in FROM/JOIN");
      if (!m.targetTable) {
        tables.insert(tables.begin(), *s.target);
        m.targetTable = 0;
        tableOffset = 1;
      }
    }
    const auto lowerIndexHints = [&](const TableSource &source) {
      std::vector<BasicIndexHint<std::string>> hints;
      for (const auto &hint : source.indexHints)
        hints.push_back({hint.kind, hint.scope, qualified(c, hint.indexes), hint.origin});
      return hints;
    };
    const auto lowerSqlServerHints = [&](const TableSource &source) {
      std::vector<BasicSqlServerTableHint<std::string>> hints;
      for (const auto &item : source.sqlServerHints) {
        BasicSqlServerTableHint<std::string> lower{item.kind, {}, qualified(c, item.seekColumns),
                                                   item.spatialCells, item.origin};
        for (const auto &index : item.indexes) {
          if (const auto *number = std::get_if<std::uint32_t>(&index)) lower.indexes.push_back(*number);
          else lower.indexes.push_back(identifier(c, std::get<NamePart>(index)));
        }
        hints.push_back(std::move(lower));
      }
      return hints;
    };
    for (const auto &t : tables) {
      ModelTable out;
      out.name = qualified(c, t.name);
      out.iotDbWildcards = t.iotDbWildcards;
      out.xuguSubpartition = t.xuguSubpartition;
      out.oracleDatabaseLink = t.oracleDatabaseLink;
      out.informixLocation = lowerInformixLocation(t.informixLocation);
      out.sqlServerTableVariable = t.sqlServerTableVariable;
      if (!t.name.empty())
        out.sourceNameOrigin={t.name.front().range.begin,t.name.back().range.end};
      if (out.informixLocation) out.sourceNameOrigin = out.informixLocation->origin;
      out.alias = t.alias ? identifier(c, *t.alias) : "";
      if (t.ydbIndexView) {
        const auto &view = *t.ydbIndexView;
        out.ydbIndexView = {view.index ? std::optional{identifier(c, *view.index)} : std::nullopt,
                            view.origin, view.nameOrigin};
      }
      if (t.questDbTimestampOverride) {
        const auto &timestamp = *t.questDbTimestampOverride;
        out.questDbTimestampOverride = {identifier(c, timestamp.column), timestamp.origin, timestamp.columnOrigin};
      }
      if (t.couchbaseSource) {
        const auto &written = *t.couchbaseSource;
        auto &source = out.couchbaseSource.emplace();
        source.kind = written.kind;
        if (written.nameSpace) source.nameSpace = identifier(c, *written.nameSpace);
        source.expression = ids.at(written.expression);
        source.keys = ids.at(written.keys);
        source.flatten = written.flatten;
        source.primaryKeysKeyword = written.primaryKeysKeyword;
        if (written.indexes) {
          auto &hints = source.indexes.emplace();
          for (const auto &hint : *written.indexes)
            hints.push_back({hint.name ? std::optional{identifier(c, *hint.name)} : std::nullopt,
                             hint.engine, hint.origin});
        }
        source.origin = written.origin;
      }
      out.inheritance = t.inheritance;
      out.partitionSelection = qualified(c, t.partitionSelection);
      out.partitionSelectionRange = t.partitionSelectionRange;
      out.indexHints = lowerIndexHints(t);
      out.sqlServerHints = lowerSqlServerHints(t);
      out.sampling = t.sampling;
      if (t.tiDbSnapshot) {
        out.tiDbSnapshot = t.tiDbSnapshot;
        m.catalogChecked = false;
        auto &timestamp = out.tiDbSnapshot->timestamp;
        timestamp = ids.at(timestamp);
        bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      if (t.snowflakeTimeTravel) {
        out.snowflakeTimeTravel = t.snowflakeTimeTravel;
        auto &snapshot = *out.snowflakeTimeTravel;
        snapshot.value = ids.at(snapshot.value);
        if (validateSnowflakeSnapshotExpression(c, m, snapshot))
          bind(m, snapshot.value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      if (t.hsqlDbHistory) {
        auto history = std::make_shared<HsqlDbHistoricalRead>(*t.hsqlDbHistory);
        const auto noRelations = std::make_shared<const Shape>();
        const auto bindBound = [&](ExprId &bound) {
          if (!bound) return;
          bound = ids.at(bound);
          bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
        };
        bindBound(history->lower);
        bindBound(history->upper);
        out.hsqlDbHistory = std::move(history);
      }
      if (t.netezzaTimeTravel) {
        out.netezzaTimeTravel = t.netezzaTimeTravel;
        const auto noRelations = std::make_shared<const Shape>();
        const auto bindBound = [&](ExprId &bound) {
          if (!bound) return;
          bound = ids.at(bound);
          bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
        };
        bindBound(out.netezzaTimeTravel->lower);
        bindBound(out.netezzaTimeTravel->upper);
      }
      if (t.oracleFlashback) {
        out.oracleFlashback = t.oracleFlashback;
        const auto noRelations = std::make_shared<const Shape>();
        const auto bindBound = [&](ExprId &bound) {
          if (!bound) return;
          bound = ids.at(bound);
          auto &value = m.expressions.at(bound);
          if (value.kind == ExprKind::Name && value.name.size() >= 2 && value.name.size() <= 3 &&
              value.name[value.name.size() - 2] == "DBMS_FLASHBACK" &&
              value.name.back() == "GET_SYSTEM_CHANGE_NUMBER" &&
              (value.name.size() == 2 || value.name.front() == "SYS")) {
            value.kind = ExprKind::Call;
            value.routineResolved = true;
            value.routineKind = RoutineKind::Scalar;
          } else {
            bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
          }
        };
        if (out.oracleFlashback->asOf) bindBound(out.oracleFlashback->asOf->value);
        if (out.oracleFlashback->versions) {
          bindBound(out.oracleFlashback->versions->lower);
          bindBound(out.oracleFlashback->versions->upper);
        }
      }
      out.finalRead = t.finalRead;
      out.clickHouseSampling = t.clickHouseSampling;
      out.postgresFunction=t.postgresFunction;
      out.inferredFunctionAlias=t.inferredFunctionAlias;
      out.sourceLateralKeyword=t.sourceLateralKeyword;
      if(t.postgresFunction!=PostgresRowFunction::None)
        out.sourceFunctionColumnAliases=t.functionColumnAliases;
      if (t.ordinalityColumn)
        out.ordinalityColumn=identifier(c,*t.ordinalityColumn);
      const bool explicitLateral = t.lateralLeft && !t.jsonTable && !t.postgresTableFunction &&
                                   !t.postgresJsonTable && !t.oracleRowSource && !t.trinoUnnest &&
                                   !t.googleSqlUnnest && !t.sparkGenerator && !t.firebirdProcedure && !t.snowflakeFlatten &&
                                   !t.redshiftSuperSource &&
                                   !t.couchbaseSource;
      out.join = explicitLateral && t.join == JoinKind::Inner ? JoinKind::Cross : t.join;
      out.condition = explicitLateral ? 0 : ids[t.condition];
      const auto *cte = out.name.size() == 1 && !out.oracleDatabaseLink && !out.informixLocation &&
          !(out.couchbaseSource && out.couchbaseSource->nameSpace)
          ? ctes.find(cteKey(out.name.front())) : nullptr;
      if (!fabricCteDefinitions.empty() && !cte && out.name.size() == 1 &&
          std::find(fabricCteDefinitions.begin(), fabricCteDefinitions.end(), cteKey(out.name.front())) !=
              fabricCteDefinitions.end())
        c.report(DiagnosticCode::UnsupportedSyntax, out.sourceNameOrigin, "recursive CTEs are unavailable in Fabric Warehouse");
      if (t.snowflakeTimeTravel && cte)
        c.report(DiagnosticCode::InvalidQueryShape, t.snowflakeTimeTravel->origin,
                 "Snowflake Time Travel cannot be applied to a common table expression");
      if (t.doltRevision) {
        out.doltRevision = t.doltRevision;
        auto &revision = *out.doltRevision;
        revision.expression = ids.at(revision.expression);
        revision.ignoredOnCte = cte != nullptr;
        if (!cte) {
          m.catalogChecked = false;
          bind(m, revision.expression, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
        }
      }
      if (out.couchbaseSource && out.couchbaseSource->expression) {
        const auto &source = *out.couchbaseSource;
        auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : visible) index += tableOffset;
        const auto shape = shapeForTables(m, visible);
        bind(m, source.expression, visible, false, ctes, outer, pendingQueries, shape);
        if (out.alias.empty()) {
          c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                   "Couchbase SQL++ expression row sources require a name or alias");
        } else {
          auto definition = std::make_shared<TableDefinition>();
          definition->name = out.alias;
          definition->complete = definition->arityKnown = false;
          definition->columns.push_back({out.alias, ValueType::Unknown});
          chargeColumns(1);
          out.definition = std::move(definition);
        }
        m.catalogChecked = false;
      } else if (out.couchbaseSource && out.couchbaseSource->nameSpace == "system") {
        m.catalogChecked = false;
      } else if (t.drillFileRead) {
        out.drillFileRead = t.drillFileRead;
        TableDefinition file;
        file.name = out.alias.empty() ? out.name.back() : out.alias;
        // The file can supply further columns even when conversion properties
        // are strict. Inline types establish only the written fields.
        file.complete = file.arityKnown = false;
        for (const auto &field : t.drillFileRead->fields) {
          const auto resolved = resolveDeclaredType(*field.type, activeProfile(), TypeUse::Declaration);
          if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, field.type->origin, resolved.error);
          auto type = resolved.type;
          type.nullability = field.notNull ? Nullability::NotNull : Nullability::Nullable;
          file.columns.push_back({field.name, valueCategory(type), std::make_shared<const SqlType>(std::move(type)),
                                  field.notNull, true});
        }
        chargeColumns(file.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(file));
        m.catalogChecked = false;
      } else if (t.spannerChangeRead) {
        auto read = std::make_shared<SpannerChangeRead>(*t.spannerChangeRead);
        const auto postgres = c.options.extension == SqlExtension::SpannerPostgres;
        const auto stream = postgres ? std::vector<std::string>{"public", read->stream}
                                     : std::vector<std::string>{read->stream};
        const auto present = catalog && catalog->current()
            ? catalog->spannerChangeStreamPresence(names, stream) : std::nullopt;
        read->streamKnown = present.value_or(false);
        if (!present) m.catalogChecked = false;
        if (present == false)
          c.report(DiagnosticCode::UnknownRoutine, out.sourceNameOrigin,
                   "Spanner change stream was dropped earlier: " + read->stream);
        for (auto &argument : read->arguments)
          argument.expression = ids.at(argument.expression);
        out.spannerChangeRead = std::move(read);
        auto definition = spannerChangeReadShape(out, c.dialect);
        chargeColumns(definition.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      } else if (t.sqliteJsonWalk) {
        if (cte ||
            (catalog && catalog->tableLookupComplete(names, out.name) && catalog->findTable(names, out.name)))
          c.report(DiagnosticCode::InvalidQueryShape, t.range,
                   "a deployed table or CTE shadows this SQLite JSON row source");
        out.sqliteJsonWalk = t.sqliteJsonWalk;
        for (auto &argument : out.sqliteJsonWalk->arguments) argument = ids.at(argument);
        auto output = sqliteJsonWalkOutput(out.alias.empty() ? out.name.back() : out.alias);
        chargeColumns(output.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(output));
      } else if (t.derbyTableFunction) {
        out.derbyTableFunction = ids.at(t.derbyTableFunction);
        auto &call = m.expressions.at(out.derbyTableFunction);
        auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : visible) index += tableOffset;
        const auto scope = shapeForTables(m, visible);
        for (const auto argument : call.operands)
          bind(m, argument, visible, false, ctes, outer, pendingQueries, scope);
        auto result = derbyTableFunctionOutput(call);
        if (!result.complete) m.catalogChecked = false;
        chargeColumns(result.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(result));
      } else if (t.firebirdProcedure) {
        out.firebirdProcedure = t.firebirdProcedure;
        auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : visible) index += tableOffset;
        const auto scope = shapeForTables(m, visible);
        for (auto &argument : out.firebirdProcedure->arguments) {
          argument = ids.at(argument);
          bind(m, argument, visible, false, ctes, outer, pendingQueries, scope);
        }
        const auto &procedure = *out.firebirdProcedure;
        auto shape = firebirdProcedureOutput(out.name, procedure.arguments.size(), procedure.origin, true);
        if (shape) {
          chargeColumns(shape->columns.size());
          out.definition = std::make_shared<const TableDefinition>(std::move(*shape));
        }
      } else if (t.sparkGenerator) {
        bindSparkGenerator(m, s, t, out, ids, tableOffset, ctes, outer, pendingQueries);
      } else if (t.redshiftSuperSource) {
        bindRedshiftSuperSource(m, s, t, out, ids.at(t.redshiftSuperSource->input), tableOffset, ctes, outer, pendingQueries);
      } else if (t.googleSqlUnnest) {
        bindGoogleSqlUnnest(m, s, t, out, ids[t.googleSqlUnnest->expression], tableOffset, ctes, outer, pendingQueries);
      } else if (t.trinoUnnest) {
        auto function = std::make_shared<ModelTrinoUnnest>();
        function->syntax = *t.trinoUnnest;
        function->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : function->argumentTables) index += tableOffset;
        const auto shape = shapeForTables(m, function->argumentTables);
        const bool restrictLeft = t.join == JoinKind::Right || t.join == JoinKind::Full;
        std::unordered_set<std::size_t> forbiddenTables;
        if (restrictLeft && t.lateralLeft) {
          for (const auto table : lateralInputs(s, t.lateralLeft, m.tables.size() - tableOffset))
            forbiddenTables.insert(table + tableOffset);
        }
        TableDefinition definition;
        definition.name = out.alias;
        for (auto &argument : function->syntax.arguments) {
          argument = ids.at(argument);
          bind(m, argument, function->argumentTables, false, ctes, outer, pendingQueries, shape);
          validateRowSourceArgument(m, argument, forbiddenTables);
          auto type = earlyRowSourceType(m, argument);
          auto fields = trinoUnnestFields(type);
          if (fields.empty()) {
            definition.arityKnown = definition.complete = false;
          } else if (definition.arityKnown) {
            if (fields.size() > c.options.limits.columnsPerQuery - definition.columns.size())
              limit("Trino UNNEST output column limit exceeded");
            definition.columns.insert(definition.columns.end(),
                                      std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
          }
        }
        if (function->syntax.withOrdinality && definition.arityKnown) {
          if (definition.columns.size() == c.options.limits.columnsPerQuery)
            limit("Trino UNNEST output column limit exceeded");
          definition.columns.push_back({{}, ValueType::Integer, std::make_shared<const SqlType>(trinoOrdinalityType())});
        }
        if (!t.columnAliases.empty()) {
          out.columnAliases = qualified(c, t.columnAliases);
          applyDerivedColumnAliases(definition, out.columnAliases,
              {t.columnAliases.front().range.begin, t.columnAliases.back().range.end});
        }
        chargeColumns(definition.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
        out.trinoUnnest = std::move(function);
      } else if (t.snowflakeFlatten) {
        auto flatten = std::make_shared<ModelSnowflakeFlatten>();
        flatten->syntax = *t.snowflakeFlatten;
        flatten->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : flatten->argumentTables) index += tableOffset;
        const auto shape = shapeForTables(m, flatten->argumentTables);
        auto &input = flatten->syntax.input;
        input = ids.at(input);
        bind(m, input, flatten->argumentTables, false, ctes, outer, pendingQueries, shape);
        validateRowSourceArgument(m, input, {}, "Snowflake FLATTEN");
        if (auto &path = flatten->syntax.path; path) {
          path = ids.at(path);
          bind(m, path, {}, false, ctes, {}, pendingQueries, shapeForTables(m, {}));
        }
        TableDefinition output;
        output.name = out.alias.empty() ? out.name.back() : out.alias;
        for (const auto &[name, declaration] : {std::pair{"SEQ", "NUMBER(38,0)"}, {"KEY", "VARCHAR"},
                                               {"PATH", "VARCHAR"}, {"INDEX", "NUMBER(38,0)"},
                                               {"VALUE", "VARIANT"}, {"THIS", "VARIANT"}}) {
          auto type = catalogTypeFromText(Dialect::Snowflake, declaration).value_or(SqlType{});
          type.nullability = Nullability::Nullable;
          output.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
        }
        chargeColumns(output.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(output));
        out.snowflakeFlatten = std::move(flatten);
      } else if (t.h2RowFunction) {
        const auto &source = *t.h2RowFunction;
        auto &function = out.h2RowFunction.emplace();
        function.kind = source.kind;
        function.arguments = source.arguments;
        function.withOrdinality = source.withOrdinality;
        function.rangeSchema = source.rangeSchema;
        function.origin = source.origin;
        TableDefinition output;
        output.name = out.alias.empty() ? out.name.back() : out.alias;
        using Kind = H2RowFunctionKind;
        const auto newColumn = [&](std::string name, const std::string &typeText) {
          auto type = catalogTypeFromText(Dialect::H2, typeText).value_or(SqlType{});
          type.nullability = Nullability::Nullable;
          output.columns.push_back({std::move(name), valueCategory(type),
              std::make_shared<const SqlType>(std::move(type))});
        };
        if (h2TypedTable(function.kind)) {
          std::set<std::string> names;
          for (const auto &column : source.columns) {
            auto name = identifier(c, column.name);
            if (!names.insert(name).second)
              c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate H2 table column: " + name);
            auto type = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c, *column.type));
            auto resolved = resolveDeclaredType(*type, activeProfile(), TypeUse::Declaration);
            if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, type->origin, resolved.error);
            resolved.type.nullability = Nullability::Nullable;
            output.columns.push_back({name, valueCategory(resolved.type),
                std::make_shared<const SqlType>(std::move(resolved.type))});
            function.columns.push_back({std::move(name), std::move(type), column.origin});
          }
        } else if (function.kind == Kind::Unnest) {
          for (std::size_t index = 0; index < function.arguments.size(); ++index) {
            if (output.columns.size() >= c.options.limits.columnsPerQuery)
              limit("H2 row function output column budget exceeded");
            output.columns.push_back({"C" + std::to_string(index + 1), ValueType::Unknown});
          }
          if (function.withOrdinality) newColumn("NORD", "INTEGER");
        } else {
          newColumn("X", "BIGINT");
        }
        if (!t.columnAliases.empty()) {
          out.columnAliases = qualified(c, t.columnAliases);
          const SourceRange aliasRange{t.columnAliases.front().range.begin, t.columnAliases.back().range.end};
          if (out.columnAliases.size() != output.columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, aliasRange,
                     "H2 row function aliases must match its output column count");
          else
            applyDerivedColumnAliases(output, out.columnAliases, aliasRange);
        }
        chargeColumns(output.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(output));
        const auto noRelations = std::make_shared<const Shape>();
        for (auto &argument : function.arguments) {
          argument = ids.at(argument);
          bind(m, argument, {}, false, ctes, {}, pendingQueries, noRelations);
        }
      } else if (t.postgresJsonTable) {
        const auto &syntax = *t.postgresJsonTable;
        auto structure = std::make_shared<ModelPostgresJsonTable>();
        structure->document = ids.at(syntax.document);
        structure->format = syntax.format;
        structure->path = syntax.path;
        if (syntax.pathName) structure->pathName = identifier(c, *syntax.pathName);
        structure->onError = syntax.onError;
        structure->onError.fallback = ids.at(syntax.onError.fallback);
        structure->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : structure->argumentTables) index += tableOffset;
        const auto shape = shapeForTables(m, structure->argumentTables);
        const auto bindArgument = [&](ExprId id) {
          if (id) bind(m, id, structure->argumentTables, false, ctes, outer, pendingQueries, shape);
        };
        bindArgument(structure->document);
        for (const auto &argument : syntax.passing) {
          const auto id = ids.at(argument.value);
          bindArgument(id);
          structure->passing.push_back({{identifier(c, argument.declaration.name), argument.declaration.format}, id});
        }
        bindArgument(structure->onError.fallback);
        TableDefinition output;
        output.name = out.alias.empty() ? out.name.back() : out.alias;
        std::set<std::string> seen;
        if (structure->pathName) seen.insert(*structure->pathName);
        structure->columns = postgresJsonTableColumns(syntax.columns, ids, output, seen, false);
        const auto bindDefaults = [&](const auto &walk, const auto &columns) -> void {
          for (const auto &column : columns) {
            bindArgument(column.onEmpty.fallback);
            bindArgument(column.onError.fallback);
            if (!column.children.empty()) walk(walk, column.children);
          }
        };
        bindDefaults(bindDefaults, structure->columns);
        if (!t.columnAliases.empty()) {
          out.columnAliases = qualified(c, t.columnAliases);
          applyDerivedColumnAliases(output, out.columnAliases, t.range);
        }
        out.definition = std::make_shared<const TableDefinition>(std::move(output));
        out.postgresJsonTable = std::move(structure);
      } else if (t.jsonTable) {
        auto structure = std::make_shared<ModelJsonTable>();
        structure->document = ids.at(t.jsonTable->document);
        structure->path = t.jsonTable->path;
        if (t.lateralLeft)
          structure->documentTables = lateralInputs(s, t.lateralLeft, m.tables.size());
        TableDefinition output;
        output.name = out.alias;
        std::set<std::string> seen;
        structure->columns = jsonTableColumns(t.jsonTable->columns, output, seen, false);
        out.definition = std::make_shared<const TableDefinition>(std::move(output));
        out.jsonTable = std::move(structure);
        const auto &visible = out.jsonTable->documentTables;
        bind(m, out.jsonTable->document, visible, false, ctes, outer, pendingQueries, shapeForTables(m, visible));
      } else if (t.oracleRowSource) {
        auto row = std::make_shared<ModelOracleRowSource>();
        row->syntax = *t.oracleRowSource;
        row->syntax.value = ids.at(row->syntax.value);
        row->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : row->argumentTables) index += tableOffset;
        const auto shape = shapeForTables(m, row->argumentTables);
        bind(m, row->syntax.value, row->argumentTables, false, ctes, outer, pendingQueries, shape,
             1, false, false, false, false, true);
        TableDefinition definition;
        definition.name = out.alias;
        definition.complete = definition.arityKnown = false;
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
        m.catalogChecked = false;
        out.oracleRowSource = std::move(row);
      } else if (t.postgresTableFunction) {
        auto function = std::make_shared<ModelPostgresTableFunction>();
        function->rowsFrom = t.postgresTableFunction->rowsFrom;
        function->withOrdinality = t.postgresTableFunction->withOrdinality;
        function->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : function->argumentTables) index += tableOffset;
        const auto scope = shapeForTables(m, function->argumentTables);
        for (const auto &member : t.postgresTableFunction->members) {
          auto &item = function->members.emplace_back();
          item.call = ids.at(member.call);
          bind(m, item.call, function->argumentTables, false, ctes, outer, pendingQueries, scope,
               1, false, false, false, false, true);
          for (const auto &column : member.columns)
            item.columns.push_back({identifier(c, column.name), lowerTypeSpec(c, column.type), column.origin});
        }
        auto definition = postgresFunctionOutput(m, out, *function);
        if (!t.columnAliases.empty()) {
          out.columnAliases = qualified(c, t.columnAliases);
          applyDerivedColumnAliases(definition, out.columnAliases, t.range);
        }
        chargeColumns(definition.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
        out.postgresTableFunction = std::move(function);
      } else if (t.sqlServerFunction) {
        auto function = std::make_shared<ModelSqlServerTableFunction>();
        function->kind = t.sqlServerFunction->kind;
        if (const auto &source = t.sqlServerFunction->fullText) {
          auto &target = function->fullText.emplace();
          target.relation = qualified(c, source->relation);
          target.relationOrigin = source->relationOrigin;
          target.target = source->target;
          target.language = source->language;
          target.limit = source->limit;
          for (const auto &column : source->columns)
            target.columns.push_back({identifier(c, column.name), column.origin});
        }
        if (t.lateralLeft)
          function->argumentTables = lateralInputs(s, t.lateralLeft, m.tables.size());
        const auto argumentShape = shapeForTables(m, function->argumentTables);
        if (t.sqlServerFunction->xmlReceiver) {
          function->xmlReceiver = ids.at(t.sqlServerFunction->xmlReceiver);
          bind(m, function->xmlReceiver, function->argumentTables, false, ctes, outer, pendingQueries, argumentShape);
        } else if (function->kind == SqlServerRowFunction::UserDefined && t.name.size() >= 2 &&
                   asciiUpper(identifier(c, t.name.back())) == "NODES") {
          bindSqlServerXmlRowReceiver(m, out, *function, t, argumentShape, outer);
        }
        for (const auto argument : t.sqlServerFunction->arguments) {
          const auto id = ids.at(argument);
          function->arguments.push_back(id);
          bind(m, id, function->argumentTables, false, ctes, outer, pendingQueries, argumentShape);
        }
        for (const auto &column : t.sqlServerFunction->columns)
          function->columns.push_back({identifier(c, column.name), lowerTypeSpec(c, column.type),
                                       ids.at(column.path), column.asJson, column.origin});
        auto definition = sqlServerFunctionOutput(m, out, *function, t.range);
        if (!t.columnAliases.empty()) {
          for (const auto &name : t.columnAliases) out.columnAliases.push_back(identifier(c, name));
          applyDerivedColumnAliases(definition, out.columnAliases, t.range);
        }
        if (function->kind == SqlServerRowFunction::XmlNodes && (out.alias.empty() || out.columnAliases.size() != 1))
          c.report(DiagnosticCode::InvalidQueryShape, t.range,
                   "the XML nodes method requires a table alias and one output column alias");
        chargeColumns(definition.columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
        out.sqlServerFunction = std::move(function);
      } else if (t.query) {
        auto frames = outer;
        if (t.lateralLeft || t.lateralOuter) {
          auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
          for (auto &index : visible) index += tableOffset;
          auto shape = shapeForTables(m, visible);
          frames.push_back({&m, std::move(visible), std::move(shape)});
        }
        out.query = run(c.ast.query(t.query), ctes, std::move(frames), nullptr, false, false,
                        s.mySqlQueryGroup ? mySqlQueryCtes : nullptr);
        auto definition = output(c.model.queries[out.query - 1]);
        if (out.ordinalityColumn) {
          chargeColumns(1);
          SqlType type;
          type.family=TypeFamily::Integer;
          type.bits=64;
          type.unsignedInteger=false;
          type.nullability=Nullability::NotNull;
          definition.columns.push_back({*out.ordinalityColumn,ValueType::Integer,
                                        std::make_shared<const SqlType>(std::move(type)),true});
        }
        if (!t.columnAliases.empty()) {
          chargeColumns(t.columnAliases.size());
          for (const auto &name : t.columnAliases) out.columnAliases.push_back(identifier(c, name));
          applyDerivedColumnAliases(definition, out.columnAliases, t.range);
        }
        applySqliteBooleanOutputNames(definition);
        deduplicateDuckDbColumns(definition);
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      } else if (t.sqlServerTableVariable) {
        out.definition = sqlServerLocalTable(names, out.name.front());
        if (out.definition) {
          chargeColumns(out.definition->columns.size());
        } else if (names.sqlServerTablesComplete) {
          c.report(DiagnosticCode::UnknownTable, out.sourceNameOrigin,
                   "table variable is not declared in this batch: " + out.name.front());
        }
      } else if (cte) {
        if (out.tiDbSnapshot)
          c.report(DiagnosticCode::InvalidQueryShape, out.tiDbSnapshot->origin,
                   "TiDB ignores AS OF TIMESTAMP on CTE references; apply it inside the CTE");
        if (out.oracleFlashback)
          c.report(DiagnosticCode::UnsupportedSyntax, out.oracleFlashback->origin,
                   "Oracle flashback on a CTE reference has no reliable historical row-source semantics");
        if (!out.partitionSelection.empty())
          c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                   "partition selection requires a physical table");
        out.query = cte->query;
        out.definition = cte->table;
        out.workingTableOf = cte->recursiveOwner;
        out.cteMaterialization = cte->materialization;
        if (cte->derbyTransition)
          out.pseudo = true;
        else if (!cte->query)
          c.report(DiagnosticCode::UnsupportedSyntax, t.range,
                   "CTE reference precedes its definition; recursive self reference requires a UNION step");
        else if (!cte->hasRows)
          c.report(DiagnosticCode::InvalidQueryShape,t.range,
                   "a data-modifying CTE needs RETURNING to be used as a row source");
        else if (cte->recursiveOwner && cte->recursiveMember != m.id)
          c.report(DiagnosticCode::UnsupportedSyntax, t.range,
                   "recursive working table must be a direct input of the recursive SELECT");
      } else if (c.dialect == Dialect::IoTDbTree) {
        // A prefix may resolve to several devices. An unmatched path legally produces no rows.
        if (catalog && t.iotDbWildcards.empty()) {
          if (auto definition = catalog->findTable(names, out.name)) {
            definition->complete = false;
            definition->arityKnown = false;
            chargeColumns(definition->columns.size());
            out.definition = std::make_shared<const TableDefinition>(std::move(*definition));
          }
        }
        m.catalogChecked = false;
      } else if (out.oracleDatabaseLink || (out.informixLocation && out.informixLocation->server) ||
                 names.informixDatabaseScope == InformixDatabaseScope::Remote ||
                 names.informixDatabaseScope == InformixDatabaseScope::Closed) {
        // The local catalog, including its negative lookups, has no authority
        // over a remote relation's columns or existence.
        m.catalogChecked = false;
      } else if (!out.tiDbSnapshot && !out.doltRevision && !tiDbHistoricalRead(m.context.tiDbReadContext) &&
                 !m.context.cockroachHistoricalRead) {
        // Historical rows can have a different schema from today's catalog.
        std::optional<TableDefinition> definition;
        std::optional<NameResolutionContext> informixDatabase;
        if (out.informixLocation && out.informixLocation->database) {
          informixDatabase = names;
          informixDatabase->database = *out.informixLocation->database;
        }
        const auto &lookupContext = informixDatabase ? *informixDatabase : names;
        const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
        if ((c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None) || edb) {
          if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
            auto resolved = edb ? script->resolveEdbRelation(names, out.name)
                                : script->resolveOracleRelation(names, out.name);
            definition = std::move(resolved.table);
            out.oracleSynonym = resolved.synonym;
          } else if (catalog) {
            definition = catalog->findTable(names, out.name);
          }
        } else if (catalog) {
          definition = catalog->findTable(lookupContext, out.name);
        }
        if (!definition && informixDatabase) m.catalogChecked = false;
        const bool ivoryDual = c.options.extension == SqlExtension::IvorySql &&
            !out.name.empty() && out.name.back() == "dual" &&
            ((out.name.size() == 1 && names.ivorySqlMode == IvorySqlMode::Oracle) ||
             (out.name.size() == 2 && out.name.front() == "sys"));
        const bool edbDual = c.options.extension == SqlExtension::EdbAdvancedServer &&
            !out.name.empty() && out.name.back() == "dual" &&
            (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "sys"));
        if (!definition && (ivoryDual || edbDual)) {
          definition.emplace();
          definition->name = "dual";
          definition->columns.push_back({"dummy", ValueType::String});
        }
        if (!definition && c.dialect == Dialect::H2 && !out.name.empty()) {
          const bool dual = out.name.size() == 1 && out.name.front() == "DUAL";
          const bool db2Dummy = supportsH2ModeFeature(c.options.extension, H2ModeFeature::DummyTable) &&
              out.name.back() == "SYSDUMMY1" &&
              (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYSIBM"));
          if (dual || db2Dummy) {
            definition.emplace();
            if (out.name.size() == 2) definition->schema = out.name.front();
            definition->name = out.name.back();
          }
        }
        if (!definition && c.options.extension == SqlExtension::Dameng &&
            out.name.size() == 1 && out.name.front() == "DUAL") {
          // DM8 exposes DUAL as an unqualified system synonym. A visible
          // catalog entry can shadow it, and SYS.DUAL is a different name.
          definition.emplace();
          definition->name = "DUAL";
          definition->columns.push_back({"DUMMY", ValueType::String});
        }
        if (!definition && c.dialect == Dialect::SapHana &&
            !out.name.empty() && out.name.back() == "DUMMY" &&
            (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYS"))) {
          definition.emplace();
          definition->name = "DUMMY";
          definition->columns.push_back({"DUMMY", ValueType::String});
        }
        if (!definition && c.dialect == Dialect::Exasol && !out.name.empty() && out.name.back() == "DUAL" &&
            (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYS"))) {
          definition.emplace();
          definition->database = names.database;
          definition->schema = "SYS";
          definition->name = "DUAL";
          definition->columns.push_back({"DUMMY", ValueType::Null});
        }
        if (!definition && c.dialect == Dialect::Firebird && out.name.size() == 1 &&
            out.name.front() == "RDB$DATABASE") {
          definition.emplace();
          definition->name = out.name.front();
          // System column availability varies by server version.
          definition->complete = false;
          definition->arityKnown = false;
        }
        if (!definition && c.dialect == Dialect::Firebird && s.kind == StatementKind::Select) {
          definition = firebirdProcedureOutput(out.name, 0, out.sourceNameOrigin, false);
          if (definition) out.firebirdProcedure = FirebirdProcedureSource{{}, out.sourceNameOrigin};
        }
        if (!definition && c.dialect == Dialect::SQLite) {
          const auto kind = sqliteJsonWalkRelation(out.name);
          if (kind && sqliteJsonWalkAvailable(c.options, *kind)) {
            out.sqliteJsonWalk = SqliteJsonWalk{*kind, {}, false, t.range};
            definition = sqliteJsonWalkOutput(out.alias.empty() ? out.name.back() : out.alias);
          }
        }
        if (definition && out.couchbaseSource &&
            (definition->name != out.name.back() ||
             (out.name.size() == 3 && (definition->database != out.name[0] || definition->schema != out.name[1]))))
          definition.reset();
        if (definition) {
          if (out.couchbaseSource) {
            definition->complete = definition->arityKnown = false;
            m.catalogChecked = false;
          }
          chargeColumns(definition->columns.size());
          out.definition =
              std::make_shared<const TableDefinition>(std::move(*definition));
        }
        using Synonym = OracleSynonymResolution;
        if (edb && (out.oracleSynonym == Synonym::Remote || out.oracleSynonym == Synonym::Unresolved ||
                    out.oracleSynonym == Synonym::Provisional)) m.catalogChecked = false;
        if (out.oracleSynonym == Synonym::Broken)
          c.report(DiagnosticCode::UnknownTable, out.sourceNameOrigin,
                   edb ? "EDB synonym target is not a visible relation" : "Oracle synonym target is no longer available");
        else if (out.oracleSynonym == Synonym::Cycle)
          c.report(DiagnosticCode::InvalidQueryShape, out.sourceNameOrigin,
                   edb ? "circular EDB synonym resolution" : "circular Oracle synonym resolution");
        else if (out.oracleSynonym == Synonym::DepthLimit)
          c.report(DiagnosticCode::ResourceLimit, out.sourceNameOrigin,
                   "synonym chain exceeds the local resolution limit");
        else if (out.oracleSynonym == Synonym::None && catalog && !out.definition &&
                 !(s.rowPolicy && s.rowPolicy->ifExists) && catalog->tableLookupComplete(lookupContext, out.name))
          c.report(DiagnosticCode::UnknownTable,
                   t.name.empty() ? t.range : out.sourceNameOrigin,
                   "table not found in supplied catalog snapshot");
        if (out.definition && out.definition->mysqlNdbEngine == true && !out.partitionSelection.empty())
          c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                   "explicit partition selection is unavailable on NDB tables");
        if (out.definition && out.definition->kind == ObjectKind::View && !out.partitionSelection.empty())
          c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                   "partition selection is unavailable on views");
      }
      if (out.hsqlDbHistory) {
        const auto &definition = out.definition;
        if (out.query || (definition && definition->kindKnown && definition->kind != ObjectKind::Table))
          c.report(DiagnosticCode::InvalidQueryShape, out.hsqlDbHistory->origin,
                   "HyperSQL FOR SYSTEM_TIME requires a versioned base table");
        else if (definition && (definition->sessionTemporary ||
                   (definition->hsqlDbTemporal && definition->hsqlDbTemporal->versioned == false)))
          c.report(DiagnosticCode::InvalidQueryShape, out.hsqlDbHistory->origin,
                   "HyperSQL FOR SYSTEM_TIME requires SYSTEM VERSIONING");
        else if (!definition || !definition->hsqlDbTemporal || !definition->hsqlDbTemporal->versioned)
          m.catalogChecked = false;
      }
      if (out.netezzaTimeTravel) {
        const auto range = out.netezzaTimeTravel->origin;
        if (out.query || (out.definition && out.definition->kindKnown &&
                          out.definition->kind != ObjectKind::Table)) {
          c.report(DiagnosticCode::InvalidQueryShape, range, "Netezza time travel requires a base table");
        } else if (out.definition && (out.definition->sessionTemporary ||
                                      out.definition->netezzaRetentionDays == 0)) {
          c.report(DiagnosticCode::InvalidQueryShape, range, "Netezza time travel requires history retention");
        } else if (out.definition) {
          auto definition = *out.definition;
          auto addColumn = [&](const char *name, Nullability nullability) {
            if (std::any_of(definition.columns.begin(), definition.columns.end(),
                            [&](const auto &column) { return column.name == name; })) return;
            SqlType timestamp;
            timestamp.family = TypeFamily::Timestamp;
            timestamp.timeZone = TimeZoneKind::Without;
            timestamp.nullability = nullability;
            definition.columns.push_back({name, ValueType::Unknown,
                std::make_shared<const SqlType>(std::move(timestamp)), nullability == Nullability::NotNull, true});
            definition.columns.back().writable = false;
          };
          chargeColumns(2);
          addColumn("_SYS_START", Nullability::NotNull);
          addColumn("_SYS_END", Nullability::Nullable);
          out.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
      if (const auto &view = out.ydbIndexView) {
        if (out.query || (out.definition && out.definition->kindKnown &&
                          out.definition->kind != ObjectKind::Table))
          c.report(DiagnosticCode::InvalidQueryShape, view->origin, "YDB VIEW requires a base table access path");
        else if (view->index && out.definition && out.definition->ydbIndexes &&
                 !out.definition->ydbIndexes->count(*view->index))
          c.report(DiagnosticCode::InvalidQueryShape, view->nameOrigin, "unknown YDB secondary index: " + *view->index);
      }
      if (out.definition && out.definition->verticaProjectionEnabled == false)
        c.report(DiagnosticCode::InvalidQueryShape, out.sourceNameOrigin,
                 "this Vertica projection was disabled earlier in the script");
      if (!out.sqlServerHints.empty())
        validateSqlServerTableHints(c, t, out, tableOffset && m.tables.empty() ? s.kind : StatementKind::Select, catalog, names);
      if (!out.indexHints.empty()) {
        const auto &first = out.indexHints.front();
        if (first.kind == IndexHintKind::IndexedBy && (out.query ||
            (out.definition && out.definition->kind == ObjectKind::View)))
          c.report(DiagnosticCode::InvalidQueryShape, first.origin,
                   "INDEXED BY requires a physical table with the specified index");
        if (c.dialect == Dialect::MySQL || c.dialect == Dialect::MariaDB) {
          std::optional<IndexHintKind> access;
          for (const auto &hint : out.indexHints) {
            if (hint.kind != IndexHintKind::Use && hint.kind != IndexHintKind::Force) continue;
            if (access && *access != hint.kind) {
              c.report(DiagnosticCode::InvalidQueryShape, hint.origin,
                       "USE INDEX and FORCE INDEX cannot be combined on the same table");
              break;
            }
            access = hint.kind;
          }
        }
      }
      if (t.sampling && (out.query || out.jsonTable ||
          (out.definition && out.definition->kind!=ObjectKind::Table &&
           out.definition->kind!=ObjectKind::MaterializedView)))
        c.report(DiagnosticCode::InvalidQueryShape,t.range,
                 "TABLESAMPLE requires a table or materialized view");
      if (t.rowMatch) {
        if (m.kind!=StatementKind::Select || t.pivot || t.unpivot)
          c.report(DiagnosticCode::UnsupportedSyntax,t.rowMatch->origin,
                   "MATCH_RECOGNIZE requires an independent SELECT relation");
        applyRowMatch(*t.rowMatch,out);
      }
      if (t.pivot) {
        if (m.targetTable == m.tables.size())
          c.report(DiagnosticCode::InvalidQueryShape, t.pivot->origin, "a PIVOT result is not a writable target");
        applyPivot(*t.pivot, ids, m, out);
      }
      if (t.unpivot) {
        if (m.targetTable==m.tables.size())
          c.report(DiagnosticCode::InvalidQueryShape,t.unpivot->origin,"an UNPIVOT result is not a writable target");
        applyUnpivot(*t.unpivot,ids,m,out);
      }
      if (out.couchbaseSource && out.couchbaseSource->keys) {
        auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : visible) index += tableOffset;
        bind(m, out.couchbaseSource->keys, visible, false, ctes, outer, pendingQueries, shapeForTables(m, visible));
      }
      const auto symbol = out.alias.empty() && !out.name.empty() ? out.name.back() : out.alias;
      if (c.dialect == Dialect::CouchbaseSql && !symbol.empty() &&
          couchbaseOuterName(outer, symbol))
        c.report(DiagnosticCode::DuplicateAlias, t.range,
                 "Couchbase SQL++ source name is already in an enclosing scope: " + symbol);
      for (const auto &existing : m.scope.tables)
        if (!symbol.empty() && existing.name == symbol &&
            (c.dialect != Dialect::Informix || !distinctInformixRelations(m, m.tables[existing.table], out)))
          c.report(DiagnosticCode::DuplicateAlias, t.range,
                   "duplicate table alias: " + symbol);
      m.scope.tables.push_back({symbol, m.tables.size()});
      m.tables.push_back(std::move(out));
    }
    for (auto argument : s.arguments)
      m.arguments.push_back(ids[argument]);
    if (s.sqlServerExecute) {
      m.sqlServerExecute = s.sqlServerExecute;
      auto &execute = *m.sqlServerExecute;
      if (execute.returnStatus) execute.returnStatus = ids.at(execute.returnStatus);
      if (execute.moduleVariable) execute.moduleVariable = ids.at(execute.moduleVariable);
      if (execute.dynamic) {
        for (auto &fragment : execute.dynamic->command) fragment = ids.at(fragment);
        if (execute.dynamic->principal) execute.dynamic->principal = ids.at(execute.dynamic->principal);
      }
      if (execute.spExecuteSql) {
        auto &system = *execute.spExecuteSql;
        if (system.statement) system.statement = ids.at(system.statement);
        if (system.declarations) system.declarations = ids.at(system.declarations);
      }
      m.transactionEffect = TransactionEffect::Dynamic;
    }
    for (const auto &window : s.namedWindows) {
      ModelSelect::NamedWindow out;
      out.name = identifier(c, window.name);
      out.specification = window.specification;
      out.source=window.source;
      out.origin = window.name.range;
      for (auto key : window.keys)
        out.keys.push_back(ids.at(key));
      m.namedWindows.push_back(std::move(out));
    }
    m.prewhere = ids[s.prewhere];
    m.qualify = ids[s.qualify];
    if (s.teradataSample) {
      auto sample = std::make_shared<TeradataSample>(*s.teradataSample);
      for (auto &group : sample->groups) group.predicate = ids.at(group.predicate);
      m.teradataSample = std::move(sample);
    }
    if (s.exasolSkyline) {
      auto skyline = std::make_shared<ExasolSkyline>(*s.exasolSkyline);
      for (auto &term : skyline->terms) term.expression = ids[term.expression];
      for (auto &key : skyline->partitionBy) key = ids[key];
      m.exasolSkyline = std::move(skyline);
    }
    if (s.manticoreOptions) {
      auto options = std::make_shared<std::vector<BasicManticoreQueryOption<std::string>>>();
      for (const auto &written : *s.manticoreOptions) {
        auto &option = options->emplace_back();
        option.name = identifier(c, written.name);
        option.value = ids.at(written.value);
        option.origin = written.origin;
        for (const auto &[key, weight] : written.weights)
          option.weights.emplace_back(identifier(c, key), weight);
      }
      m.manticoreOptions = std::move(options);
    }
    if (s.tdengineWindow) {
      m.tdengineWindow = s.tdengineWindow;
      for (auto &key : m.tdengineWindow->keys) key = ids.at(key);
      for (auto &value : m.tdengineWindow->fillValues) value = ids.at(value);
    }
    if (s.questDbLatest) {
      m.questDbLatest = s.questDbLatest;
      m.questDbLatest->timestamp = ids.at(m.questDbLatest->timestamp);
      for (auto &key : m.questDbLatest->keys) key = ids.at(key);
    }
    if (s.questDbSample) {
      m.questDbSample = s.questDbSample;
      for (auto &fill : m.questDbSample->fill) fill.value = ids.at(fill.value);
    }
    m.systemTime = ids[s.systemTime];
    m.verticaProjectionSegmentation = ids.at(s.verticaProjectionSegmentation);
    m.fabricWarehouseFromFirst = s.fabricWarehouseFromFirst;
    m.fabricWarehouseOrderAll = s.fabricWarehouseOrderAll;
    m.fabricWarehouseSnapshot = s.fabricWarehouseSnapshot;
    m.groupByAll = s.groupByAll;
    m.groupQuantifier = s.groupQuantifier;
    if (s.cqlRead) {
      m.cqlRead = s.cqlRead;
      m.cqlRead->perPartitionLimit = ids.at(s.cqlRead->perPartitionLimit);
    }
    if (s.cqlWrite) {
      m.cqlWrite = s.cqlWrite;
      m.cqlWrite->ttl = ids.at(s.cqlWrite->ttl);
      m.cqlWrite->timestamp = ids.at(s.cqlWrite->timestamp);
    }
    if (s.limitBy) {
      m.limitBy = *s.limitBy;
      m.limitBy->count = ids.at(m.limitBy->count);
      m.limitBy->offset = ids.at(m.limitBy->offset);
      for (auto &key : m.limitBy->keys) key = ids.at(key);
      for (auto &item : m.limitBy->order) item.expression = ids.at(item.expression);
    }
    if (s.vitessSequence) {
      auto read = std::make_shared<VitessSequenceRead>(*s.vitessSequence);
      read->count = ids.at(read->count);
      m.vitessSequence = std::move(read);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.where = ids[s.where];
    if (const auto &cursor = s.currentOf) {
      auto &positioned = m.currentOf.emplace();
      positioned.name = identifier(c, cursor->name);
      positioned.kind = cursor->kind;
      positioned.origin = cursor->origin;
      positioned.nameOrigin = cursor->nameOrigin;
      if (c.dialect == Dialect::PostgreSQL || cursor->kind == CursorReferenceKind::Variable) {
        const auto local = std::find_if(names.localSymbols().begin(), names.localSymbols().end(), [&](const auto &symbol) {
          if (symbol.name.size() != 1 || symbol.name.front() != positioned.name)
            return false;
          return c.dialect != Dialect::PostgreSQL ||
              (symbol.sqlType && !symbol.sqlType->arrayDimensions &&
               !symbol.sqlType->opaqueName.empty() && symbol.sqlType->opaqueName.back() == "refcursor");
        });
        if (local != names.localSymbols().end()) positioned.localSymbol = local->symbol;
      }
    }
    if (s.rowPolicy) {
      const auto &source = *s.rowPolicy;
      auto policy = std::make_shared<ModelRowPolicy>();
      policy->action = source.action;
      policy->name = identifier(c, source.name);
      policy->behavior = source.behavior;
      policy->command = source.command;
      policy->ifExists = source.ifExists;
      policy->dropBehavior = source.dropBehavior;
      policy->check = ids.at(source.check);
      if (source.newName) policy->newName = identifier(c, *source.newName);
      for (const auto &role : source.roles) {
        const auto name = role.name ? std::optional<std::string>{identifier(c, *role.name)} : std::nullopt;
        policy->roles.push_back({role.kind, name});
      }
      m.rowPolicy = std::move(policy);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      if (m.targetTable) {
        const auto &table = m.tables.at(*m.targetTable);
        if (table.definition && table.definition->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   "PostgreSQL row policies require a table");
      }
    }
    m.having = ids[s.having];
    if (s.hierarchy) {
      m.hierarchy = s.hierarchy;
      m.hierarchy->startWith = ids.at(s.hierarchy->startWith);
      m.hierarchy->connectBy = ids.at(s.hierarchy->connectBy);
    }
    m.limit = ids[s.limit.count];
    m.offset = ids[s.limit.offset];
    m.limitSyntax = s.limit.syntax;
    m.limitWithTies = s.limit.withTies;
    m.limitUnit = s.limit.unit;
    if (s.limit.rowNumberRange) {
      const auto &range = *s.limit.rowNumberRange;
      m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
    }
    for (auto id : s.groupBy)
      m.groupBy.push_back(ids[id]);
    for (const auto &binding : s.couchbaseBindings)
      m.couchbaseBindings.push_back({binding.kind, identifier(c, binding.name), ids.at(binding.value), binding.origin});
    if (m.ksqlQuery && m.ksqlQuery->partition)
      for (auto &id : m.ksqlQuery->partition->keys) id = ids.at(id);
    for(const auto &set:s.groupingSets) {
      std::vector<ExprId> mapped;for(auto id:set)mapped.push_back(ids.at(id));m.groupingSets.push_back(std::move(mapped));
    }
    m.accessDistinctRow = s.accessDistinctRow;
    m.irisDistinctBy = s.irisDistinctBy;
    m.irisNoLock = s.irisNoLock;
    for (const auto key : s.distinctOn)
      m.distinctOn.push_back(ids.at(key));
    for (const auto &order : s.orderBy)
      m.orderBy.push_back(lowerOrder(order));
    if (s.sparkPartitioning) {
      auto partition = std::make_shared<SparkPartitioning>(*s.sparkPartitioning);
      for (auto &key : partition->keys) key = ids.at(key);
      for (auto &key : partition->localOrder) key = lowerOrder(key);
      m.sparkPartitioning = std::move(partition);
    }
    if (s.ddl) {
      m.ddl = lowerDdl(c, s.kind, *s.ddl, ids);
      if (m.context.edbCompatibility && c.options.postgresAtLeast(12) &&
          m.kind == StatementKind::Create && m.ddl->object == ObjectKind::Table &&
          !s.source && m.ddl->likeTable.empty() && !m.ddl->postgresForeignTable &&
          !m.ddl->postgresPartitionLink && !m.ddl->edbTableRowIds) {
        m.ddl->edbTableRowIds = EdbTableRowIds{m.context.edbCompatibility->defaultWithRowIds, std::nullopt};
      }
      if (m.context.edbCompatibility && m.context.edbCompatibility->dateColumnsTimestamp) {
        const auto storeDateWithTime = [](auto &type) {
          if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front()) ||
              asciiUpper(type.name.front()) != "DATE" || !type.arguments.empty() || !type.modifiers.empty()) return;
          type.name.front() = "timestamp";
          type.arguments = {{TokenKind::Number, "0"}};
        };
        for (auto &column : m.ddl->definitions) storeDateWithTime(column.type);
        for (auto &action : m.ddl->actions) {
          if (action.column) storeDateWithTime(action.column->type);
          if (action.type) storeDateWithTime(*action.type);
        }
      }
      if (isDb2ForI(c.options.extension)) validateDb2iNames(c, *s.ddl, *m.ddl);
      if (m.ddl->couchbaseNamespace)
        bind(m, m.ddl->couchbaseNamespace->options, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (const auto &native = s.ddl->trino) {
        const auto option = [&](ExprId value) {
          if (const auto range = trinoColumnOrQuery(c, value))
            c.report(DiagnosticCode::InvalidQueryShape, *range,
                     "Trino property values and column defaults cannot reference columns or subqueries");
        };
        for (const auto &property : native->properties) option(property.value);
        for (const auto &column : native->columnProperties)
          for (const auto &property : column.second) option(property.value);
        for (const auto &column : s.ddl->definitions) option(column.defaultValue);
        if (catalog)
          for (const auto &like : native->likes) {
            const auto name = qualified(c, like.table);
            if (!catalog->findTable(names, name) && catalog->tableLookupComplete(names, name))
              c.report(DiagnosticCode::UnknownTable, like.origin, "table used by Trino LIKE is not in the supplied catalog");
          }
      }
      if (s.ddl->postgresNamespace && !s.ddl->postgresNamespace->elements.empty())
        lowerPostgresSchemaElements(*s.ddl->postgresNamespace, *m.ddl);
      const auto &ddl = *m.ddl;
      if (ddl.snowflakeClone) {
        const auto &clone = *ddl.snowflakeClone;
        if (clone.snapshot && validateSnowflakeSnapshotExpression(c, m, *clone.snapshot))
          bind(m, clone.snapshot->value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
        if (!clone.snapshot && ddl.object == ObjectKind::Table && catalog &&
            !(ddl.ifNotExists && catalog->findTable(names, ddl.name))) {
          const auto relation = catalog->findTable(names, clone.source);
          const auto &source = s.ddl->snowflakeClone->source;
          const SourceRange origin{source.front().range.begin, source.back().range.end};
          if (!relation && catalog->tableLookupComplete(names, clone.source))
            c.report(DiagnosticCode::UnknownTable, origin, "Snowflake clone source table was not found");
          else if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "Snowflake table clones require a source table");
        }
      }
      if (ddl.verticaProjection) {
        const auto noRelations = std::make_shared<const Shape>();
        bind(m, ddl.verticaProjection->lower, {}, false, ctes, {}, pendingQueries, noRelations);
        bind(m, ddl.verticaProjection->upper, {}, false, ctes, {}, pendingQueries, noRelations);
      }
      if (ddl.db2BusinessPeriod) validateDb2BusinessPeriod(c, *s.ddl, ddl);
      if (ddl.athenaTable) validateAthenaTable(c, ddl);
      if (ddl.athenaPartitionChange) validateAthenaPartitionChange(c, m, catalog);
      if (ddl.sapAseTableLock && s.kind == StatementKind::Alter && catalog) {
        const auto relation = catalog->findTable(names, ddl.name);
        const auto &target = s.ddl->name;
        const SourceRange origin{target.front().range.begin, target.back().range.end};
        if (!relation && catalog->tableLookupComplete(names, ddl.name))
          c.report(DiagnosticCode::UnknownTable, origin, "SAP ASE table to alter was not found");
        else if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "SAP ASE LOCK scheme requires a base table");
      }
      if (c.options.extension == SqlExtension::Spanner && s.kind == StatementKind::Create && ddl.object == ObjectKind::Table)
        validateSpannerGoogleTable(c, ddl, *s.ddl);
      if (ddl.spannerInterleave && catalog && catalog->current()) {
        const auto &interleave = *ddl.spannerInterleave;
        const auto parent = catalog->findTable(names, interleave.parent);
        if (!parent && catalog->tableLookupComplete(names, interleave.parent))
          c.report(DiagnosticCode::UnknownTable, interleave.origin, "Spanner interleave parent is not in the catalog");
        if (parent && parent->primaryKeyKnown && !parent->primaryKey.empty()) {
          std::vector<std::string> childKey;
          const BasicConstraint<std::string, std::vector<std::string>> *childPrimary = nullptr;
          for (const auto &constraint : ddl.constraints)
            if (constraint.kind == ConstraintKind::PrimaryKey) {
              childPrimary = &constraint;
              childKey = constraint.columns;
            }
          for (const auto &column : ddl.definitions)
            for (const auto &constraint : column.constraints)
              if (constraint.kind == ConstraintKind::PrimaryKey) childKey.push_back(column.name);
          if (childKey.size() < parent->primaryKey.size() ||
              !std::equal(parent->primaryKey.begin(), parent->primaryKey.end(), childKey.begin()))
            c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                     "Spanner child primary key must start with the parent primary-key columns in order");
          else for (std::size_t i = 0; i < parent->primaryKey.size(); ++i) {
            checkStop(c);
            const auto &key = parent->primaryKey[i];
            if (c.options.extension == SqlExtension::Spanner && parent->spannerKeyDescending &&
                i < parent->spannerKeyDescending->size()) {
              const bool descending = childPrimary && i < childPrimary->spannerKeyDescending.size() &&
                  childPrimary->spannerKeyDescending[i].value_or(false);
              if (parent->spannerKeyDescending->at(i) != descending)
                c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                         "Spanner child and parent primary-key columns have different sort orders: " + key);
            }
            const auto parentColumn = std::find_if(parent->columns.begin(), parent->columns.end(),
                [&](const auto &column) { return column.name == key; });
            const auto childColumn = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
                [&](const auto &column) { return column.name == key; });
            if (parentColumn == parent->columns.end() || !parentColumn->sqlType ||
                parentColumn->sqlType->family == TypeFamily::Unknown || childColumn == ddl.definitions.end()) continue;
            const auto resolved = resolveDeclaredType(childColumn->type, activeProfile(), TypeUse::Declaration);
            const auto &source = *parentColumn->sqlType;
            const auto &target = resolved.type;
            if (target.family != TypeFamily::Unknown && (source.family != target.family ||
                source.arrayDimensions != target.arrayDimensions ||
                (source.bits && target.bits && source.bits != target.bits)))
              c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                       "Spanner child and parent primary-key columns have different types: " + key);
            if (c.options.extension == SqlExtension::Spanner) {
              const bool declaredParentKey = parent->spannerKeyDescending.has_value();
              if (source.family == target.family && source.length != target.length &&
                  (declaredParentKey || (source.length && target.length)))
                c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                         "Spanner child and parent primary-key columns have different lengths: " + key);
              const bool childNotNull = childColumn->nullable == false;
              if ((parentColumn->nonNullKnown && !childNotNull) ||
                  (source.nullability == Nullability::Nullable && childNotNull))
                c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                         "Spanner child and parent primary-key columns have different nullability: " + key);
            }
          }
        }
      }
      if (c.dialect == Dialect::Trino && ddl.object == ObjectKind::MaterializedView &&
          s.kind != StatementKind::Create && catalog && catalog->current()) {
        const auto &parts = s.ddl->name;
        const SourceRange range{parts.front().range.begin, parts.back().range.end};
        const auto target = catalog->findTable(names, ddl.name);
        if (target && target->kindKnown && target->kind != ObjectKind::MaterializedView)
          c.report(DiagnosticCode::InvalidQueryShape, range, "Trino materialized view command targets a different relation type");
        else if (!target && !ddl.ifExists && catalog->tableLookupComplete(names, ddl.name))
          c.report(DiagnosticCode::UnknownTable, range, "Trino materialized view does not exist");
      }
      if (ddl.object == ObjectKind::Type && c.dialect != Dialect::SQLServer) {
        std::set<std::string> names;
        for (const auto &attribute : ddl.definitions) {
          checkStop(c);
          if (!names.insert(attribute.name).second)
            c.report(DiagnosticCode::DuplicateAlias, attribute.origin, "duplicate composite attribute: " + attribute.name);
        }
        if (ddl.postgresEnumLabels)
          for (const auto &label : *ddl.postgresEnumLabels) {
            checkStop(c);
            if (!names.insert(label.value).second)
              c.report(DiagnosticCode::InvalidQueryShape, label.origin, "duplicate ENUM label: " + label.value);
          }
      }
      if (catalog && catalog->current() && ddl.object == ObjectKind::View && s.source &&
          (s.kind == StatementKind::Alter || ddl.sqlServerCreateOrAlter)) {
        const auto &spelling = s.ddl->name;
        const SourceRange origin{spelling.front().range.begin, spelling.back().range.end};
        const auto target = catalog->findTable(names, ddl.name);
        if (target && target->kind != ObjectKind::View)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "view definition targets an object that is not a view");
        if (!target && s.kind == StatementKind::Alter && catalog->tableLookupComplete(names, ddl.name))
          c.report(DiagnosticCode::UnknownTable, origin, "view to alter not found in supplied catalog snapshot");
      }
      if (ddl.postgresRefresh) {
        const auto &refresh = *ddl.postgresRefresh;
        if (refresh.concurrently && refresh.withData == false)
          c.report(DiagnosticCode::InvalidQueryShape, refresh.origin,
                   "PostgreSQL CONCURRENTLY cannot be combined with WITH NO DATA");
        if (catalog && catalog->current()) {
          const auto target = catalog->findTable(names, ddl.name);
          const SourceRange nameRange{s.ddl->name.front().range.begin, s.ddl->name.back().range.end};
          if (!target && catalog->tableLookupComplete(names, ddl.name))
            c.report(DiagnosticCode::UnknownTable, nameRange, "materialized view to refresh does not exist");
          else if (target && target->kind != ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, nameRange, "REFRESH requires a materialized view");
          else if (target && refresh.concurrently && target->postgresMaterializedViewPopulated == false)
            c.report(DiagnosticCode::InvalidQueryShape, nameRange,
                     "a concurrent refresh requires a populated PostgreSQL materialized view");
        }
      }
      if (ddl.partition && s.kind == StatementKind::Create)
        validateTablePartition(c, m, *s.ddl->partition);
      if (ddl.partitionOperation && catalog) {
        const auto &operation = *ddl.partitionOperation;
        const auto &target = operation.exchangeTable;
        if (!target.empty()) {
          const auto table = catalog->findTable(names, target);
          const auto &source = s.ddl->partitionOperation->exchangeTable;
          const SourceRange origin{source.front().range.begin, source.back().range.end};
          if (!table && catalog->tableLookupComplete(names, target))
            c.report(DiagnosticCode::UnknownTable, origin,
                     "exchange table not found in supplied catalog snapshot");
          else if (table && table->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "EXCHANGE PARTITION requires a base table");
        }
      }
      if (catalog && ddl.commentColumn) {
        if (const auto table = catalog->findTable(names, ddl.name); table && table->complete &&
            std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
              return catalog->columnNameEquals(column.name, *ddl.commentColumn);
            }))
          c.report(DiagnosticCode::UnknownColumn, s.ddl->commentColumn->range,
                   "comment target column not found: " + *ddl.commentColumn);
      }
      for (const auto &signature : ddl.routineIdentities)
        if (signature)
          for (const auto &argument : signature->arguments) {
            if (argument.type.anchor != TypeAnchor::None) continue;
            const auto resolved = resolveDeclaredType(argument.type, c.dialect, TypeUse::Signature);
            if (!resolved.error.empty())
              c.report(DiagnosticCode::InvalidQueryShape, argument.type.origin, resolved.error);
          }
      if (ddl.partitionOperation && ddl.partitionOperation->partitionMethod)
        validatePartitionAlterBounds(c, m);
      if (c.dialect == Dialect::Teradata && !ddl.onCommit.empty() && !ddl.temporary)
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Teradata ON COMMIT requires a temporary table");
      if (!ddl.distribution.empty() || c.dialect == Dialect::TiDB)
        validateDistribution(ddl, s.kind);
      if (ddl.object == ObjectKind::Index && c.options.extension == SqlExtension::YugabyteDb) {
        const bool gin = !ddl.indexMethod.empty() &&
            (ddl.indexMethod.back() == "gin" || ddl.indexMethod.back() == "ybgin");
        if (ddl.tabletCount && (ddl.yugabyteIndexHasRangePrefix() || gin))
          c.report(DiagnosticCode::InvalidQueryShape, ddl.yugabyteSplitOrigin,
                   "SPLIT INTO requires a hash-sharded YugabyteDB index");
        if (!ddl.yugabyteSplitPoints.empty() && (!ddl.yugabyteIndexHasRangePrefix() || gin))
          c.report(DiagnosticCode::InvalidQueryShape, ddl.yugabyteSplitOrigin,
                   "SPLIT AT VALUES requires a range-sharded YugabyteDB index");
        if (ddl.keys.size() > 1) {
          bool priorRange = ddl.keys.front().yugabyteOrder != YugabyteIndexOrder::Hash;
          for (auto i = std::max<std::size_t>(1, ddl.keys.front().yugabyteHashGroupSize);
               i < ddl.keys.size(); ++i) {
            const auto &key = ddl.keys[i];
            if (key.yugabyteOrder == YugabyteIndexOrder::Hash) {
              c.report(DiagnosticCode::InvalidQueryShape, key.yugabyteOrderOrigin,
                       key.yugabyteHashGroupSize ? "a hash group must be the first index key" :
                       priorRange ? "a hash index key cannot follow a range key" :
                                    "multiple hash keys must be written as a single hash group");
              if (key.yugabyteHashGroupSize) i += key.yugabyteHashGroupSize - 1;
            } else {
              priorRange = true;
            }
          }
        }
        for (const auto &point : ddl.yugabyteSplitPoints) {
          checkStop(c);
          if (point.bounds.size() > ddl.keys.size())
            c.report(DiagnosticCode::InvalidQueryShape, point.origin,
                     "a split point cannot contain more values than index keys");
          for (const auto &bound : point.bounds)
            if (bound.expression && m.expressions[bound.expression].kind == ExprKind::Null)
              c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                       "NULL is not allowed in a YugabyteDB range split point");
        }
      }
      if (ddl.couchbaseNamespace || ddl.couchbaseIndex)
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      else if (s.kind == StatementKind::DeclareTableVariable)
        m.transactionEffect = TransactionEffect::PreservesTransaction;
      else if (c.dialect == Dialect::IoTDbTree)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      else if (c.dialect == Dialect::SqlAnywhere)
        m.transactionEffect = ddl.sqlAnywhereTemporaryTable &&
            ddl.sqlAnywhereTemporaryTable->scope == SqlAnywhereTemporaryScope::DeclaredLocal
            ? TransactionEffect::NonTransactionalWithoutCommit : TransactionEffect::ImplicitCommit;
      else if (c.dialect == Dialect::Snowflake)
        m.transactionEffect = ddl.snowflakeDynamicTable &&
                ddl.snowflakeDynamicTable->action == SnowflakeDynamicAction::Refresh
            ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::ImplicitCommit;
      else if (c.dialect == Dialect::Oracle || c.dialect == Dialect::H2)
        m.transactionEffect = TransactionEffect::ImplicitCommit;
      else if (isMySqlDialect(c.dialect))
        m.transactionEffect =
            ddl.temporary && (s.kind == StatementKind::Create ||
                              s.kind == StatementKind::Drop)
                ? TransactionEffect::NonTransactionalWithoutCommit
                : TransactionEffect::ImplicitCommit;
      else if ((ddl.object == ObjectKind::Database &&
                (c.dialect != Dialect::PostgreSQL ||
                 (c.options.extension != SqlExtension::None && c.options.extension != SqlExtension::OpenGauss) ||
                 s.kind != StatementKind::Alter ||
                 (ddl.postgresNamespace && ddl.postgresNamespace->action == PgNamespaceAction::Tablespace))) ||
               ddl.postgresIndexConcurrently ||
               (ddl.postgresPartitionLink && ddl.postgresPartitionLink->action == PgPartitionLinkAction::DetachConcurrently) ||
               (ddl.sqlServerAlterIndex && ddl.sqlServerAlterIndex->resumable))
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      else
        m.transactionEffect = TransactionEffect::TransactionalDdl;
      const bool createsTable = (s.kind == StatementKind::Create ||
          s.kind == StatementKind::DeclareTableVariable) && (ddl.object == ObjectKind::Table ||
          (c.dialect == Dialect::SQLServer && ddl.object == ObjectKind::Type));
      const bool namedCtasShape = s.source &&
          (usesPartialCtasNames(c.options.extension) || ddl.netezzaTable || ddl.timesTenTable || ddl.teradataCtas);
      if ((createsTable && (!ddl.definitions.empty() || !ddl.tableIndexes.empty() || ddl.lakehouseLayout || ddl.mppLayout || ddl.questDbTable || ddl.monetDbTable || ddl.postgresPartition ||
                            ddl.postgresPartitionLink || namedCtasShape)) ||
          (s.kind == StatementKind::Alter && ddl.object != ObjectKind::View) || ddl.object == ObjectKind::Index) {
        ModelTable local;
        local.name =
            ddl.object == ObjectKind::Index ? ddl.indexedTable : ddl.name;
        if (createsTable) {
          TableDefinition def;
          if (ddl.postgresPartitionLink) {
            const auto parent = catalog ? catalog->findTable(names, ddl.postgresPartitionLink->relation) : std::nullopt;
            if (parent) def = *parent;
            else def.complete = def.arityKnown = false;
          }
          def.name = local.name.back();
          const bool spannerPostgres = c.options.extension == SqlExtension::SpannerPostgres;
          for (const auto &col : ddl.definitions) {
            if (isLakehouseSql(c.dialect) || isMppSql(c.dialect) || c.dialect == Dialect::Informix ||
                c.dialect == Dialect::SapHana || c.dialect == Dialect::Phoenix ||
                c.dialect == Dialect::QuestDb || c.dialect == Dialect::CnosDb ||
                c.dialect == Dialect::IoTDbTable || c.dialect == Dialect::Tdengine ||
                c.options.extension == SqlExtension::RisingWave || c.options.extension == SqlExtension::GBase8a ||
                c.options.extension == SqlExtension::GBase8c ||
                isIgniteSql(c.dialect) || c.dialect == Dialect::Access || isInterSystemsSql(c.dialect) || isEmbeddedJavaSql(c.dialect) ||
                c.dialect == Dialect::Flink || spannerPostgres)
              def.columns.push_back(declaredColumn(col,
                  c.dialect == Dialect::H2 || spannerPostgres ? activeProfile() : DialectProfile{c.dialect}));
            else def.columns.push_back({col.name, col.type.arrayDimensions
                                                    ? ValueType::Unknown
                                                    : typeCategory(col.type.name, c.dialect)});
          }
          chargeColumns(def.columns.size());
          local.definition =
              std::make_shared<const TableDefinition>(std::move(def));
          local.pseudo = true;
        } else if (catalog && !local.name.empty()) {
          auto definition = catalog->findTable(names, local.name);
          if (ddl.sqlServerAlterIndex && catalog->current() && !definition &&
              std::none_of(local.name.begin(), local.name.end(), [](const auto &part) { return part.empty(); }) &&
              catalog->tableLookupComplete(names, local.name)) {
            const auto &host = s.ddl->indexedTable;
            c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                     "ALTER INDEX target table or view not found");
          }
          if (ddl.couchbaseIndex && !definition && catalog->current() && catalog->tableLookupComplete(names, local.name)) {
            const auto &host = s.ddl->indexedTable;
            c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                     "Couchbase index target collection not found");
          }
          if (ddl.sapIqIndex && !definition && catalog->current() && catalog->tableLookupComplete(names, local.name)) {
            const auto &host = s.ddl->indexedTable;
            c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                     "SAP IQ index target table not found");
          }
          if (s.kind == StatementKind::Create && ddl.object == ObjectKind::Index &&
              c.dialect == Dialect::PostgreSQL && catalog->current()) {
            const auto &host = s.ddl->indexedTable;
            const SourceRange origin{host.front().range.begin, host.back().range.end};
            if (!definition && catalog->tableLookupComplete(names, local.name))
              c.report(DiagnosticCode::UnknownTable, origin, "index target relation not found");
            if (definition && definition->kind == ObjectKind::View)
              c.report(DiagnosticCode::InvalidQueryShape, origin, "an ordinary PostgreSQL view cannot be indexed");
            if (definition && definition->complete) {
              for (std::size_t i = 0; i < ddl.includeColumns.size(); ++i) {
                checkStop(c);
                if (std::none_of(definition->columns.begin(), definition->columns.end(),
                    [&](const auto &column) { return columnEquals(column.name, ddl.includeColumns[i]); }))
                  c.report(DiagnosticCode::UnknownColumn, s.ddl->includeColumns[i].range, "included index column not found");
              }
            }
          }
          if (definition) {
            chargeColumns(definition->columns.size());
            local.definition =
                std::make_shared<const TableDefinition>(std::move(*definition));
          }
        }
        if (ddl.partition && s.kind == StatementKind::Alter)
          validateTablePartition(c, m, *s.ddl->partition, local.definition.get());
        if (c.options.extension == SqlExtension::CockroachDb && s.kind == StatementKind::Create &&
            ddl.object == ObjectKind::Index && !ddl.includeColumns.empty()) {
          std::set<std::string> seen;
          for (const auto &key : ddl.keys) {
            const auto &value = m.expressions[key.expression];
            if (value.kind == ExprKind::Name && value.name.size() == 1)
              seen.insert(value.name.front());
          }
          if (local.definition && local.definition->primaryKeyKnown)
            seen.insert(local.definition->primaryKey.begin(), local.definition->primaryKey.end());
          for (std::size_t i = 0; i < ddl.includeColumns.size(); ++i) {
            checkStop(c);
            if (!seen.insert(ddl.includeColumns[i]).second)
              c.report(DiagnosticCode::InvalidQueryShape, s.ddl->includeColumns[i].range,
                       "index already contains stored column: " + ddl.includeColumns[i]);
          }
        }
        if (!local.name.empty()) {
          m.scope.tables.push_back({local.name.back(), m.tables.size()});
          m.tables.push_back(std::move(local));
        }
      }
    }
    if (s.target && m.targetTable) {
      m.target = m.tables[*m.targetTable];
      if (m.target->definition && m.target->definition->monetDbAccessMode) {
        const auto mode = *m.target->definition->monetDbAccessMode;
        const bool insert = m.kind == StatementKind::Insert;
        const bool update = m.kind == StatementKind::Update || m.kind == StatementKind::Delete || m.kind == StatementKind::Merge;
        if ((insert && mode == MonetDbAccessMode::ReadOnly) || (update && mode != MonetDbAccessMode::ReadWrite))
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "MonetDB table access mode does not allow this write");
      }
      if (m.target->definition && m.target->definition->snowflakeDynamicTable)
        c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                 "Snowflake dynamic tables are read-only");
      if (m.target->sqlServerTableVariable) {
        const auto *binding = sqlServerLocalTableBinding(names, m.target->name.front());
        if (binding && binding->readOnly)
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "table-valued parameter " + binding->name() + " is READONLY");
      }
    }
    for (const auto &r : s.relations) {
      ModelRelation out;
      out.left = r.left;
      out.right = r.right;
      out.table = r.table + tableOffset;
      const bool explicitLateral = lowerLateralAsApply(s, r);
      out.join = explicitLateral && r.join == JoinKind::Inner ? JoinKind::Cross : r.join;
      if (c.dialect == Dialect::Trino && r.right) {
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left && s.tables.at(right.table).trinoUnnest) {
          if (r.condition) {
            const auto &on = c.ast.expression(r.condition);
            if (on.kind != ExprKind::Boolean || asciiUpper(on.value) != "TRUE")
              c.report(DiagnosticCode::InvalidQueryShape, on.range, "Trino JOIN involving UNNEST requires ON TRUE");
          } else if (!r.usingColumns.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, r.usingColumns.front().range,
                     "Trino JOIN involving UNNEST requires ON TRUE");
          }
        }
      }
      if (isMySqlDialect(c.dialect) && r.join == JoinKind::Cross && (r.condition || !r.usingColumns.empty())) {
        out.join = JoinKind::Inner;
        out.sourceJoinKind = JoinKind::Cross;
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left) m.tables.at(right.table + tableOffset).join = JoinKind::Inner;
      }
      out.ksqlJoinWindow = r.ksqlJoinWindow;
      if (r.questDbTimeJoin) {
        auto timeJoin = std::make_shared<ModelQuestDbTimeJoin>();
        timeJoin->kind = r.questDbTimeJoin->kind;
        timeJoin->origin = r.questDbTimeJoin->origin;
        timeJoin->tolerance = r.questDbTimeJoin->tolerance;
        for (const auto &key : r.questDbTimeJoin->sameNameKeys)
          timeJoin->sameNameKeys.push_back({identifier(c, key.name), key.origin});
        out.questDbTimeJoin = std::move(timeJoin);
      }
      out.condition = explicitLateral ? 0 : ids[r.condition];
      out.natural = r.natural;
      out.lateral = r.lateral;
      out.implicitLateral = r.implicitLateral;
      out.fixedOrder = r.fixedOrder;
      out.comma = r.comma;
      if (c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SparkSql || c.dialect == Dialect::Snowflake)
        out.sourceLateralKeyword = r.explicitLateral;
      if(c.dialect==Dialect::PostgreSQL) out.sourceJoinKind=r.join;
      for (const auto &col : r.usingColumns)
        out.usingColumns.push_back(identifier(c, col));
      m.relations.push_back(std::move(out));
    }
    m.from = s.from;
    m.sourceFrom = s.from;
    if (s.pragma) {
      const auto &in = *s.pragma;
      m.pragma = ModelPragma{qualified(c, in.name), in.style, ids.at(in.argument)};
    }
    if (s.sqliteMaintenance) {
      const auto &in = *s.sqliteMaintenance;
      const auto filename = ids.at(in.filename);
      m.sqliteMaintenance = ModelSqliteMaintenance{in.action, qualified(c, in.target), filename, in.targetRange};
      if (in.action == SqliteMaintenanceAction::Vacuum)
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      bind(m, filename, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
    }
    if (s.sqlServerUpdateStatistics) {
      const auto &syntax = *s.sqlServerUpdateStatistics;
      auto &statistics = m.sqlServerUpdateStatistics.emplace();
      statistics.table = qualified(c, syntax.table);
      statistics.parenthesized = syntax.parenthesized;
      statistics.options = syntax.options;
      statistics.tableOrigin = syntax.tableOrigin;
      std::set<std::string> written;
      for (const auto &part : syntax.statistics) {
        checkStop(c);
        auto name = identifier(c, part);
        if (!written.insert(name).second)
          c.report(DiagnosticCode::InvalidQueryShape, part.range, "statistics name appears more than once");
        statistics.statistics.push_back(std::move(name));
      }
      if (catalog && !catalog->findTable(names, statistics.table) &&
          catalog->tableLookupComplete(names, statistics.table))
        c.report(DiagnosticCode::UnknownTable, statistics.tableOrigin,
                 "UPDATE STATISTICS target not found in the supplied catalog");
      validateSqlServerStatisticsOptions(c, statistics.options, false);
    }
    if (s.sqlServerCreateStatistics) {
      const auto &syntax = *s.sqlServerCreateStatistics;
      auto &statistics = m.sqlServerCreateStatistics.emplace();
      statistics.name = identifier(c, syntax.name);
      statistics.table = qualified(c, syntax.table);
      statistics.tableOrigin = syntax.tableOrigin;
      statistics.filter = ids.at(syntax.filter);
      statistics.options = syntax.options;
      for (const auto &column : syntax.columns)
        statistics.columns.push_back(identifier(c, column));
      const auto *definition = m.tables.empty() ? nullptr : m.tables.front().definition.get();
      validateTargetColumns(statistics.columns, syntax.columns, definition, "statistics");
      validateSqlServerStatisticsOptions(c, statistics.options, true, statistics.filter != 0);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (!s.sqlServerDropStatistics.empty()) {
      std::set<std::pair<std::vector<std::string>, std::string>> written;
      for (const auto &target : s.sqlServerDropStatistics) {
        checkStop(c);
        auto table = qualified(c, target.table);
        auto name = identifier(c, target.name);
        auto key = table;
        auto keyName = name;
        if (catalog && catalog->columnNameEquals("a", "A")) {
          for (auto &part : key) part = asciiUpper(part);
          keyName = asciiUpper(name);
        }
        if (!written.emplace(std::move(key), std::move(keyName)).second)
          c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics name appears more than once on this relation");
        if (catalog && catalog->current()) {
          if (!catalog->findTable(names, table) && catalog->tableLookupComplete(names, table))
            c.report(DiagnosticCode::UnknownTable, target.origin, "DROP STATISTICS target not found in the supplied catalog");
          const auto indexes = catalog->listTableIndexes(names, table, c.options.limits.columnsPerQuery);
          if (std::any_of(indexes.begin(), indexes.end(), [&](const auto &index) { return columnEquals(index, name); }))
            c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics owned by an index require DROP INDEX");
        }
        m.sqlServerDropStatistics.push_back({std::move(table), std::move(name), target.origin, target.nameOrigin});
      }
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.postgresStatistics) {
      const auto &syntax = *s.postgresStatistics;
      auto &statistics = m.postgresStatistics.emplace();
      statistics.action = syntax.action;
      statistics.ifExists = syntax.ifExists;
      statistics.ifNotExists = syntax.ifNotExists;
      statistics.kinds = syntax.kinds;
      statistics.elements = syntax.elements;
      statistics.target = syntax.target;
      statistics.targetOrigin = syntax.targetOrigin;
      statistics.dropBehavior = syntax.dropBehavior;
      if (syntax.newName) statistics.newName = identifier(c, *syntax.newName);
      if (syntax.relationAlias) statistics.relationAlias = identifier(c, *syntax.relationAlias);
      statistics.owner.kind = syntax.owner.kind;
      if (syntax.owner.name) statistics.owner.name = identifier(c, *syntax.owner.name);
      for (const auto &name : syntax.names) statistics.names.push_back(qualified(c, name));
      for (auto &element : statistics.elements) element.expression = ids.at(element.expression);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.sqlServerBulkInsert) {
      const auto &syntax = *s.sqlServerBulkInsert;
      auto bulk = std::make_shared<BasicSqlServerBulkInsert<std::string>>();
      bulk->sourceKind = syntax.sourceKind;
      bulk->format = syntax.format;
      bulk->sourceLocation = syntax.sourceLocation;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      for (const auto &item : syntax.options) {
        BasicSqlServerBulkOption<std::string> option{item.kind, true, item.ignored, item.origin};
        std::visit([&](const auto &value) {
          using Value = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<Value, std::vector<BasicSqlServerBulkOrder<NamePart>>>) {
            std::vector<BasicSqlServerBulkOrder<std::string>> columns;
            columns.reserve(value.size());
            for (const auto &column : value) {
              checkStop(c);
              auto name = identifier(c, column.column);
              if (!item.ignored && definition && definition->complete &&
                  std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &candidate) {
                    return columnEquals(candidate.name, name);
                  }))
                c.report(DiagnosticCode::UnknownColumn, column.column.range, "BULK INSERT ORDER column not found");
              columns.push_back({std::move(name), column.descending, column.origin});
            }
            option.value = std::move(columns);
          } else {
            option.value = value;
          }
        }, item.value);
        bulk->options.push_back(std::move(option));
      }
      m.sqlServerBulkInsert = std::move(bulk);
    }
    if (s.fabricCopy) {
      const auto &source = *s.fabricCopy;
      auto copy = std::make_shared<BasicFabricCopy<std::string>>();
      copy->format = source.format;
      copy->sources = source.sources;
      copy->options = source.options;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto *identity = definition && definition->fabricWarehouse && definition->fabricWarehouse->identity
                                 ? &*definition->fabricWarehouse->identity : nullptr;
      const auto identityInsert = std::find_if(source.options.begin(), source.options.end(), [](const auto &option) {
        return option.kind == FabricCopyOptionKind::IdentityInsert;
      });
      const bool copyIdentity = identityInsert != source.options.end() && std::get<bool>(identityInsert->value);
      bool mapsIdentity = false;
      for (const auto &mapping : source.columns) {
        checkStop(c);
        auto name = identifier(c, mapping.target);
        if (std::any_of(copy->columns.begin(), copy->columns.end(), [&](const auto &column) {
              return columnEquals(column.target, name);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, mapping.target.range, "Fabric COPY target column appears more than once");
        if (definition && definition->complete &&
            std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &column) {
              return columnEquals(column.name, name);
            }))
          c.report(DiagnosticCode::UnknownColumn, mapping.target.range, "Fabric COPY target column not found");
        if (identity && columnEquals(*identity, name)) {
          mapsIdentity = true;
          if (mapping.defaultValue)
            c.report(DiagnosticCode::InvalidQueryShape, mapping.origin, "Fabric COPY cannot supply a default for its IDENTITY column");
        }
        const auto value = ids.at(mapping.defaultValue);
        if (value)
          bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
        copy->columns.push_back({std::move(name), value, mapping.sourceField, mapping.origin});
      }
      if (identity && (copyIdentity ? !copy->columns.empty() && !mapsIdentity : copy->columns.empty() || mapsIdentity))
        c.report(DiagnosticCode::InvalidQueryShape, s.range, copyIdentity
            ? "Fabric COPY with IDENTITY_INSERT ON must map the IDENTITY column in its column list"
            : "Fabric COPY with IDENTITY_INSERT OFF requires a column list that omits the IDENTITY column");
      m.fabricCopy = std::move(copy);
    }
    if (s.copy) {
      const auto &syntax = *s.copy;
      auto copy = std::make_shared<ModelCopy>();
      static_cast<CopyOptions &>(*copy) = syntax;
      copy->columns = qualified(c, syntax.columns);
      copy->forceQuote = qualified(c, syntax.forceQuote);
      copy->forceNotNull = qualified(c, syntax.forceNotNull);
      copy->forceNull = qualified(c, syntax.forceNull);
      if (const auto error = copyOptionError(*copy, s.range)) c.report(error->code, error->range, error->message);
      const auto checkColumns = [&](const auto &cols, const auto &parts, bool force) {
        std::set<std::string> seen;
        for (std::size_t i = 0; i < cols.size(); ++i) {
          checkStop(c);
          if (!force && !seen.insert(cols[i]).second)
            c.report(DiagnosticCode::InvalidQueryShape, parts[i].range, "COPY column appears more than once");
          if (m.target && m.target->definition && m.target->definition->complete &&
              std::none_of(m.target->definition->columns.begin(),m.target->definition->columns.end(),
                           [&](const auto &column){return columnEquals(column.name,cols[i]);}))
            c.report(DiagnosticCode::UnknownColumn, parts[i].range, "COPY column not found in the supplied catalog");
          if (force && !copy->columns.empty() && std::find(copy->columns.begin(),copy->columns.end(),cols[i])==copy->columns.end())
            c.report(DiagnosticCode::InvalidQueryShape, parts[i].range, "COPY FORCE column is not in the transfer column list");
        }
      };
      checkColumns(copy->columns, syntax.columns, false);
      checkColumns(copy->forceQuote, syntax.forceQuote, true);
      checkColumns(copy->forceNotNull, syntax.forceNotNull, true);
      checkColumns(copy->forceNull, syntax.forceNull, true);
      if (s.where && !pendingQueries.queries.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(ids.at(s.where)).origin,
                 "COPY WHERE does not accept a subquery");
      m.copy = std::move(copy);
    }
    if (s.vacuum) {
      using Kind = VacuumOptionKind;
      const auto &in = *s.vacuum;
      auto vacuum = std::make_shared<ModelVacuum>();
      vacuum->options = in.options;
      const auto last = [&](Kind kind) -> const VacuumOption * {
        const auto option = std::find_if(in.options.rbegin(), in.options.rend(),
                                         [&](const auto &value) { return value.kind == kind; });
        return option == in.options.rend() ? nullptr : &*option;
      };
      const auto enabled = [&](Kind kind, bool defaultValue = false) {
        const auto option = last(kind);
        if (!option) return defaultValue;
        const auto value = std::get_if<bool>(&option->argument);
        return !value || *value;
      };
      if (enabled(Kind::Full)) {
        if (const auto *parallel = last(Kind::Parallel); parallel && std::get<int>(parallel->argument) > 0)
          c.report(DiagnosticCode::InvalidQueryShape, parallel->origin, "VACUUM FULL cannot run in parallel");
        if (enabled(Kind::DisablePageSkipping))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::DisablePageSkipping)->origin,
                   "VACUUM FULL cannot disable page skipping");
        if (!enabled(Kind::ProcessToast, true))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::ProcessToast)->origin,
                   "VACUUM FULL requires PROCESS_TOAST");
      }
      const bool analyze = enabled(Kind::Analyze);
      for (const auto &target : in.targets) {
        checkStop(c);
        auto name = qualified(c, target.name);
        auto columns = qualified(c, target.columns);
        if (!columns.empty() && !analyze)
          c.report(DiagnosticCode::InvalidQueryShape, target.columns.front().range,
                   "VACUUM column lists require the ANALYZE option");
        if (catalog) {
          const auto table = catalog->findTable(names, name);
          if (!table && catalog->tableLookupComplete(names, name))
            c.report(DiagnosticCode::UnknownTable, {target.name.front().range.begin, target.name.back().range.end},
                     "VACUUM target not found in supplied catalog snapshot");
          if (table && table->complete && table->arityKnown) for (std::size_t i = 0; i < columns.size(); ++i) {
            if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return catalog->columnNameEquals(column.name, columns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, target.columns[i].range,
                       "VACUUM column not found in supplied catalog snapshot");
          }
        }
        vacuum->targets.push_back({std::move(name), std::move(columns), target.origin});
      }
      m.vacuum = std::move(vacuum);
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.mysqlHandler) {
      const auto &input = *s.mysqlHandler;
      auto command = std::make_shared<ModelMySqlHandler>();
      command->action = input.action;
      command->name = qualified(c, input.name);
      command->nameOrigin = input.nameOrigin;
      command->indexOrigin = input.indexOrigin;
      command->access = input.access;
      if (input.index) command->index = identifier(c, *input.index);
      if (input.alias) command->alias = identifier(c, *input.alias);
      if (input.action == MySqlHandlerAction::Open && catalog) {
        const auto table = catalog->findTable(names, command->name);
        if (table && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, input.nameOrigin, "HANDLER OPEN requires a base table");
        else if (!table && catalog->current() && catalog->tableLookupComplete(names, command->name))
          c.report(DiagnosticCode::UnknownTable, input.nameOrigin, "HANDLER OPEN table not found");
      }
      if (input.action == MySqlHandlerAction::Read) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto active = script ? script->mysqlHandler(command->name.front()) : std::nullopt;
        ModelTable table;
        table.name = command->name; // The open handle's name is the visible SQL qualifier.
        table.alias = command->name.front();
        if (active && active->open) {
          if (auto definition = catalog->findTable(names, active->table)) {
            chargeColumns(definition->columns.size());
            if (command->index && !s.arguments.empty()) {
              auto keys = asciiUpper(*command->index) == "PRIMARY" && definition->primaryKeyKnown
                  ? definition->primaryKey : catalog->tableIndexKeys(names, active->table, *command->index);
              if (!keys.empty() && s.arguments.size() > keys.size())
                c.report(DiagnosticCode::InvalidQueryShape, input.indexOrigin,
                         "HANDLER key value count exceeds the number of index parts");
            }
            table.definition = std::make_shared<const TableDefinition>(std::move(*definition));
          }
        }
        m.scope.tables.push_back({table.alias, m.tables.size()});
        m.tables.push_back(std::move(table));
        ModelRelation relation;
        relation.table = m.tables.size() - 1;
        m.relations.push_back(relation);
        m.from = static_cast<RelationId>(m.relations.size());
      }
      m.mysqlHandler = std::move(command);
    }
    if (s.tableLock) {
      const auto &input = *s.tableLock;
      auto lock = std::make_shared<ModelTableLock>();
      lock->mode = input.mode;
      lock->nowait = input.nowait;
      lock->waitSeconds = input.waitSeconds;
      lock->decimalWaitSeconds = input.decimalWaitSeconds;
      std::set<std::pair<std::string, std::string>> sessionAliases;
      for (const auto &target : input.targets) {
        checkStop(c);
        auto name = qualified(c, target.name);
        const SourceRange range{target.name.front().range.begin, target.name.back().range.end};
        if (catalog) {
          const auto object = catalog->findTable(names, name);
          if (!object && catalog->current() && catalog->tableLookupComplete(names, name))
            c.report(DiagnosticCode::UnknownTable, range, "lock target not found in supplied catalog snapshot");
          if (object && c.dialect == Dialect::PostgreSQL && object->kind == ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, range, "PostgreSQL cannot lock a materialized view with LOCK TABLE");
          if (object && c.dialect == Dialect::Db2 &&
              (object->kind != ObjectKind::Table || object->sessionTemporary || object->schema == "SYSIBM"))
            c.report(DiagnosticCode::InvalidQueryShape, range,
                     "Db2 LUW LOCK TABLE requires a persistent user table or a federated nickname");
          if (object && target.partition && object->kind == ObjectKind::View)
            c.report(DiagnosticCode::InvalidQueryShape, range, "an Oracle partition lock requires a table");
        }
        const auto partition = target.partition
            ? std::optional<std::string>{identifier(c, *target.partition)} : std::nullopt;
        const auto alias = target.alias
            ? std::optional<std::string>{identifier(c, *target.alias)} : std::nullopt;
        if (target.sessionMode) {
          const auto &database = name.size() == 2 ? name.front() : names.database;
          if (!sessionAliases.emplace(database, alias.value_or(name.back())).second)
            c.report(DiagnosticCode::DuplicateAlias, target.alias ? target.alias->range : range,
                     "duplicate table or alias in LOCK TABLES");
        }
        lock->targets.push_back({std::move(name), partition, target.inheritance,
                                 target.subpartition, target.origin, alias, target.sessionMode});
      }
      m.tableLock = std::move(lock);
      if (isMySqlDialect(c.dialect)) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.kind == StatementKind::UnlockTables)
      m.transactionEffect = TransactionEffect::Dynamic;
    if (s.athenaUnload) {
      auto command = std::make_shared<BasicAthenaUnload<std::string>>();
      const auto &syntax = *s.athenaUnload;
      command->destination = syntax.destination;
      command->destinationOrigin = syntax.destinationOrigin;
      command->origin = syntax.origin;
      for (const auto &property : syntax.properties) {
        checkStop(c);
        if (const auto range = trinoColumnOrQuery(c, property.value))
          c.report(DiagnosticCode::InvalidQueryShape, *range, "Athena UNLOAD properties cannot reference columns or subqueries");
        command->properties.push_back({identifier(c, property.name), ids.at(property.value), property.origin});
      }
      m.athenaUnload = std::move(command);
    }
    if (s.trinoSession) {
      const auto &syntax = *s.trinoSession;
      auto &command = m.trinoSession.emplace();
      command.action = syntax.action;
      command.name = qualified(c, syntax.name);
      command.value = ids.at(syntax.value);
      command.origin = syntax.origin;
      command.role = syntax.role;
      command.roleCatalog = qualified(c, syntax.roleCatalog);
      for (const auto &entry : syntax.path) command.path.push_back(qualified(c, entry));
      if (const auto range = trinoColumnOrQuery(c, syntax.value))
        c.report(DiagnosticCode::InvalidQueryShape, *range, "Trino session values cannot reference columns or subqueries");
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (m.drillCommand && m.drillCommand->kind != DrillCommandKind::Use) {
      auto definition = drillCommandOutput(m.drillCommand->kind);
      chargeColumns(definition.columns.size());
      if (m.where) {
        // The metadata command evaluates WHERE against its own output columns.
        for (auto &expression : m.expressions)
          if (expression.kind == ExprKind::Name && expression.name.size() == 1)
            expression.name.front() = asciiUpper(expression.name.front());
      }
      ModelTable output;
      output.name = {definition.name};
      output.pseudo = true;
      output.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.scope.tables.push_back({output.name.front(), 0});
      m.tables.push_back(std::move(output));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.inspection) {
      const auto &in = *s.inspection;
      ModelInspection inspection;
      inspection.kind = in.kind; inspection.object = in.object;
      inspection.scope = in.scope; inspection.full = in.full;
      inspection.extended = in.extended; inspection.ifNotExists = in.ifNotExists;
      inspection.target = qualified(c, in.target);
      if (in.database) inspection.database = identifier(c, *in.database);
      if (in.column) inspection.column = identifier(c, *in.column);
      inspection.pattern = ids.at(in.pattern);
      inspection.escape = ids.at(in.escape);
      inspection.jobCount = in.jobCount;
      inspection.diagnosticOptions = in.diagnosticOptions;
      inspection.pinotTableType = in.pinotTableType;
      if (in.doltRevision) {
        inspection.doltRevision = in.doltRevision;
        auto &revision = *inspection.doltRevision;
        revision.expression = ids.at(revision.expression);
        bind(m, revision.expression, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        m.catalogChecked = false;
      }
      inspection.legacyReplicationTerminology = in.legacyReplicationTerminology;
      inspection.replicationChannel = in.replicationChannel;
      const bool relation = in.kind == InspectionKind::Columns ||
          (in.kind == InspectionKind::Describe && in.object == InspectionObject::Table) ||
          in.kind == InspectionKind::TableStatistics ||
          (in.kind == InspectionKind::Grants && in.object == InspectionObject::Table) ||
          in.kind == InspectionKind::Indexes || (in.kind == InspectionKind::CreateDefinition &&
          (in.object == InspectionObject::Table || in.object == InspectionObject::View ||
           in.object == InspectionObject::MaterializedView));
      if (relation && catalog && !inspection.doltRevision && !inspection.target.empty()) {
        auto targetName = inspection.target;
        if (inspection.pinotTableType)
          targetName.back() += *inspection.pinotTableType == PinotTableType::Offline ? "_OFFLINE" : "_REALTIME";
        if (inspection.database && targetName.size() == 1)
          targetName.insert(targetName.begin(), *inspection.database);
        if (!catalog->findTable(names, targetName) && catalog->tableLookupComplete(names, targetName))
          c.report(DiagnosticCode::UnknownTable,
                   {in.target.front().range.begin, in.target.back().range.end},
                   "inspection target not found in supplied catalog snapshot");
      }
      addInspectionOutput(m, inspectionOutput(inspection, names, c.options));
      m.inspection = std::move(inspection);
    }
    if (s.vitessShow) {
      const auto &syntax = *s.vitessShow;
      auto show = std::make_shared<ModelVitessShow>();
      show->kind = syntax.kind;
      show->table = qualified(c, syntax.table);
      show->migrationId = syntax.migrationId;
      show->pattern = ids.at(syntax.pattern);
      show->filter = ids.at(syntax.filter);
      show->filterIgnored = syntax.filterIgnored;
      show->origin = syntax.origin;
      show->route = syntax.route;
      if (show->kind == VitessShowKind::Migrations || show->kind == VitessShowKind::MigrationLogs) {
        const auto &route = names.vitessTarget;
        if (route && route->tablet != VitessTablet::Default && route->tablet != VitessTablet::Unknown &&
            route->tablet != VitessTablet::Primary)
          c.report(DiagnosticCode::InvalidQueryShape, show->origin, "Vitess migration inspection requires a primary tablet route");
      }
      addInspectionOutput(m, vitessShowOutput(*show));
      m.vitessShow = std::move(show);
    }
    if (m.vitessExplain) addInspectionOutput(m, vitessExplainOutput(m.vitessExplain->mode));


    if (s.target) {
      ModelTable reference;
      reference.name = qualified(c, s.target->name);
      reference.oracleDatabaseLink = s.target->oracleDatabaseLink;
      reference.informixLocation = lowerInformixLocation(s.target->informixLocation);
      reference.sqlServerTableVariable = s.target->sqlServerTableVariable;
      reference.alias = s.target->alias ? identifier(c, *s.target->alias) : "";
      reference.inheritance = s.target->inheritance;
      reference.partitionSelection = qualified(c, s.target->partitionSelection);
      reference.partitionSelectionRange = s.target->partitionSelectionRange;
      if (c.options.extension == SqlExtension::MySqlNdb && s.kind == StatementKind::Insert &&
          catalog && !reference.partitionSelection.empty()) {
        const auto target = catalog->findTable(names, reference.name);
        if (target && target->mysqlNdbEngine == true)
          c.report(DiagnosticCode::InvalidQueryShape, reference.partitionSelectionRange,
                   "explicit partition selection is unavailable on NDB tables");
      }
      reference.indexHints = lowerIndexHints(*s.target);
      reference.sqlServerHints = lowerSqlServerHints(*s.target);
      if (!tableOffset && !reference.sqlServerHints.empty())
        validateSqlServerTableHints(c, *s.target, reference, s.kind, catalog, names);
      m.targetReference = std::move(reference);
    }
    if (s.valuesQuery) {
      const auto width = s.rows.front().size();
      if (width > c.options.limits.columnsPerQuery)
        limit("VALUES output column limit exceeded");
      chargeColumns(width);
      TableDefinition definition;
      definition.name = "__values_result";
      for (std::size_t i = 0; i < width; ++i) {
        auto name = (c.dialect == Dialect::H2 ? "C" : "column") + std::to_string(i + 1);
        if (c.dialect == Dialect::MySQL) name = "column_" + std::to_string(i);
        if (c.dialect == Dialect::Drill || c.dialect == Dialect::Druid) name = "EXPR$" + std::to_string(i);
        definition.columns.push_back({name, ValueType::Unknown});
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.range;
        column.name = {name};
        column.binding = ColumnBinding{0, i, m.id};
        m.projections.push_back({ExprId(m.expressions.size()), name});
        m.expressions.push_back(std::move(column));
      }
      ModelTable result;
      result.name = {definition.name};
      result.pseudo = true;
      result.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.tables.push_back(std::move(result));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.ddl && !m.tables.empty()) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (tableOffset) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      const auto targetRoot = RelationId(m.relations.size());
      if (m.from) {
        ModelRelation cross;
        cross.left = targetRoot;
        cross.right = m.from;
        cross.join = JoinKind::Cross;
        m.relations.push_back(cross);
        m.from = RelationId(m.relations.size());
      } else
        m.from = targetRoot;
    }
    Visible visible;
    for (std::size_t i = 0; i < m.tables.size(); ++i)
      visible.push_back(i);
    auto shapes = relationShapes(m);
    auto shape = m.from ? shapes[m.from - 1] : std::make_shared<const Shape>();
    queryShapes[m.id] = shape;
    const auto visibleShape = shape;
    for (const auto &table : m.tables)
      if (table.sqliteJsonWalk)
        for (const auto argument : table.sqliteJsonWalk->arguments)
          bind(m, argument, visible, false, ctes, outer, pendingQueries, visibleShape);
    // H2 accepts FOR UPDATE OF names for compatibility and ignores those names.
    if (!s.rowLocks.empty() && c.dialect != Dialect::H2)
      validateRowLockTargets(s, m, visible, shape);
    if (trigger && !trigger->drop) {
      trigger->when = ids.at(s.trigger->when);
      const auto firstQuery = c.model.queries.size();
      derbyTriggerTables.parent = ctes.visibleScope();
      const auto &sources = trigger->derby ? derbyTriggerTables : ctes;
      bind(m, trigger->when, visible, false, sources, outer, pendingQueries, visibleShape);
      auto triggerScope = outer;
      triggerScope.push_back({&m, visible, visibleShape});
      for (auto step : s.trigger->body) trigger->body.push_back(run(c.ast.query(step), sources, triggerScope));
      if (trigger->derby) validateDerbyTrigger(c, m, firstQuery);
      if (!triggerSchema.empty()) for (std::size_t i = firstQuery; i < c.model.queries.size(); ++i) {
        const auto &step = c.model.queries[i];
        for (const auto &table : step.tables)
          if (!table.query && !table.pseudo && table.name.size() == 2 &&
              asciiUpper(table.name[0]) != asciiUpper(triggerSchema))
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "SQLite persistent trigger body references another schema");
      }
    }
    auto lowerAssignments = [&](const std::vector<Assignment> &in,
                                std::vector<Assignment> &out) {
      for (const auto &a : in) {
        Assignment b;
        for (auto e : a.targets)
          b.targets.push_back(ids[e]);
        b.value = ids[a.value];
        b.sqlServerVariable = ids[a.sqlServerVariable];
        b.sqlServerOperation = a.sqlServerOperation;
        out.push_back(std::move(b));
      }
    };
    lowerAssignments(s.assignments, m.assignments);
    const auto lowerPortion = [&](std::optional<Db2BusinessPortion> portion) {
      if (portion) {
        portion->from = ids.at(portion->from);
        portion->to = ids.at(portion->to);
      }
      return portion;
    };
    m.db2BusinessPortion = lowerPortion(s.db2BusinessPortion);
    m.mergeOn = ids.at(s.mergeOn);
    m.db2MergeElseIgnore = s.db2MergeElseIgnore;
    for (const auto &in : s.mergeClauses) {
      ModelMergeClause out;
      out.match = in.match;
      out.action = in.action;
      out.condition = ids.at(in.condition);
      out.deleteWhere = ids.at(in.deleteWhere);
      out.defaultValues = in.defaultValues;
      out.identityOverride = in.identityOverride;
      out.db2Signal = in.db2Signal;
      out.db2BusinessPortion = lowerPortion(in.db2BusinessPortion);
      if (out.db2Signal) out.db2Signal->message = ids.at(out.db2Signal->message);
      out.origin = in.origin;
      for (const auto &col : in.columns)
        out.columns.push_back(identifier(c, col));
      for (auto id : in.values)
        out.values.push_back(ids.at(id));
      lowerAssignments(in.assignments, out.assignments);
      m.mergeClauses.push_back(std::move(out));
    }
    m.couchbaseUpdates = s.couchbaseUpdates;
    for (auto &term : m.couchbaseUpdates) {
      term.target = ids.at(term.target);
      term.value = ids.at(term.value);
      term.when = ids.at(term.when);
      for (auto &iterator : term.iterators) iterator.input = ids.at(iterator.input);
    }
    if (s.couchbaseInsert) {
      m.couchbaseInsert = *s.couchbaseInsert;
      auto &insert = *m.couchbaseInsert;
      insert.key = ids.at(insert.key);
      insert.value = ids.at(insert.value);
      insert.options = ids.at(insert.options);
    }
    m.vitessRows = ids.at(s.vitessRows);
    for (const auto &row : s.rows) {
      std::vector<ExprId> values;
      for (auto e : row)
        values.push_back(ids[e]);
      m.rows.push_back(std::move(values));
    }
    for (const auto &p : s.returning) {
      const auto expression = ids.at(p.expression);
      const bool implicitZone = !p.alias && c.dialect == Dialect::PostgreSQL && c.options.extension != SqlExtension::DuckDb &&
                                m.expressions.at(expression).kind == ExprKind::AtTimeZone;
      ModelProjection projection{expression, p.alias ? identifier(c, *p.alias) : implicitZone ? "timezone" : ""};
      projection.implicitAlias = implicitZone;
      m.returning.push_back(std::move(projection));
    }
    for (auto e : s.returningInto)
      m.returningInto.push_back(ids[e]);
    for (auto e : s.oracleBulkSelectInto)
      m.oracleBulkSelectInto.push_back(ids[e]);
    m.oracleBulkReturning = s.oracleBulkReturning;
    if (s.outputInto) {
      const auto &syntax=*s.outputInto;
      auto &sink=m.outputInto.emplace();
      sink.table=qualified(c,syntax.table);
      sink.tableVariable=syntax.tableVariable;
      sink.origin=syntax.origin;
      sink.tableOrigin=syntax.tableOrigin;
      for (const auto &col:syntax.columns) sink.columns.push_back(identifier(c,col));
      for (const auto &p:syntax.projections)
        sink.projections.push_back({ids.at(p.expression),p.alias?identifier(c,*p.alias):""});
      const auto table=catalog && !sink.table.empty()?catalog->findTable(names,sink.table):std::nullopt;
      const auto *binding = sink.tableVariable.empty() ? nullptr :
          sqlServerLocalTableBinding(names, sink.tableVariable);
      const auto local = binding ? binding->definition : nullptr;
      if (binding && binding->readOnly)
        c.report(DiagnosticCode::InvalidQueryShape, sink.tableOrigin,
                 "table-valued parameter " + binding->name() + " is READONLY");
      const auto *tableDefinition = local ? local.get() : table ? &*table : nullptr;
      if (!sink.tableVariable.empty() && !local && names.sqlServerTablesComplete)
        c.report(DiagnosticCode::UnknownTable, sink.tableOrigin,
                 "OUTPUT INTO table variable is not declared in this batch: " + sink.tableVariable);
      if (!sink.table.empty()) {
        if (table && table->kind!=ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape,sink.tableOrigin,"OUTPUT INTO requires a table");
        else if (!table && catalog && catalog->tableLookupComplete(names,sink.table))
          c.report(DiagnosticCode::UnknownTable,sink.tableOrigin,"OUTPUT INTO table not found");
      }
      validateTargetColumns(sink.columns,syntax.columns,tableDefinition,"OUTPUT INTO");
      if (!sink.columns.empty() && sink.columns.size()!=sink.projections.size() &&
          std::none_of(sink.projections.begin(),sink.projections.end(),[&](const auto &p) {
            return m.expressions.at(p.expression).kind==ExprKind::Star;
          }))
        c.report(DiagnosticCode::InvalidQueryShape,sink.origin,"OUTPUT projection count differs from the INTO columns");
    }
    m.replaceExisting = s.replaceExisting;
    m.cockroachUpsert = s.cockroachUpsert;
    m.nativeUpsert = s.nativeUpsert;
    m.cockroachReturningNothing = s.cockroachReturningNothing;
    m.mySqlDelayed = s.mySqlDelayed;
    for (const auto &arm : s.conflicts) {
      checkStop(c);
      auto &out = m.conflicts.emplace_back();
      out.action = arm.action;
      out.origin = arm.origin;
      out.actionRange = arm.actionRange;
      out.selectLock = arm.selectLock;
      out.targetWhere = ids.at(arm.targetWhere);
      out.where = ids.at(arm.where);
      lowerAssignments(arm.assignments, out.assignments);
      if (arm.constraint) out.constraint = identifier(c, *arm.constraint);
      if (arm.rowAlias) {
        out.rowAlias = identifier(c, *arm.rowAlias);
        std::set<std::string> aliases;
        for (const auto &part : arm.columnAliases) {
          auto name = identifier(c, part);
          if (!aliases.insert(asciiUpper(name)).second)
            c.report(DiagnosticCode::DuplicateAlias, part.range,
                     "duplicate inserted column alias: " + name);
          out.columnAliases.push_back(std::move(name));
        }
      }
      for (const auto &target : arm.targets) {
        auto &mapped = out.targets.emplace_back();
        mapped.expression = ids.at(target.expression);
        mapped.collation = qualified(c, target.collation);
        mapped.sort = target.sort;
        mapped.parenthesized = target.parenthesized;
        mapped.operatorClass = qualified(c, target.operatorClass);
        for (const auto &option : target.operatorClassOptions)
          mapped.operatorClassOptions.push_back({qualified(c, option.name), option.argument});
      }
    }
    if (s.source) {
      const bool createAs = c.dialect == Dialect::PostgreSQL && s.kind == StatementKind::Create &&
          s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::MaterializedView) &&
          (loweringDepth == 1 || commandBody);
      const bool prepared = c.dialect == Dialect::PostgreSQL && m.prepared &&
                            m.prepared->action == PreparedAction::Prepare;
      const auto outerParameters = names.postgresPreparedParameters;
      if (prepared && !m.prepared->parameterTypes.empty()) {
        auto declared = std::make_shared<std::vector<SqlType>>();
        for (const auto &syntax : m.prepared->parameterTypes) {
          const auto resolved = resolveDeclaredType(syntax, c.dialect, TypeUse::Signature);
          if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, resolved.error);
          auto base = resolved.type;
          base.precision.reset();
          base.scale.reset();
          base.length.reset();
          base.nullability = Nullability::Unknown;
          if (base.arrayDimensions) base.arrayDimensions = 1;
          declared->push_back(std::move(base));
        }
        names.postgresPreparedParameters = std::move(declared);
      }
      const bool oracleSequenceSource = c.dialect == Dialect::Oracle &&
          ((s.kind == StatementKind::Insert && !s.oracleMultiInsert) ||
           (s.kind == StatementKind::Create && s.ddl &&
            (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::MaterializedView)));
      if (m.mysqlExplain && m.mysqlExplain->schema)
        names.database = names.schema = *m.mysqlExplain->schema;
      const bool oracleViewSource = c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
          m.ddl && (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView);
      const auto originalSchema = names.schema;
      if (oracleViewSource && m.ddl->name.size() == 2) names.schema = m.ddl->name.front();
      const auto sourceDiagnostics = c.diagnostics.size();
      if (m.ddl && m.ddl->duckDbMacro) {
        m.source = lowerDuckDbMacroBody(*m.ddl->duckDbMacro, c.ast.query(s.source), ctes, outer);
      } else {
        struct RestoreCatalog {
          const CatalogSnapshot *&active;
          const CatalogSnapshot *previous;
          ~RestoreCatalog() { active = previous; }
        } restore{catalog, catalog};
        // A fingerprint describes the statement text. The server does not
        // resolve its references against the deployed catalog.
        if (s.cockroachExplain && s.cockroachExplain->mode == CockroachExplainMode::Fingerprint)
          catalog = nullptr;
        m.source = run(c.ast.query(s.source), ctes, outer, nullptr,
                       s.h2Explain || s.db2Explain || s.postgresExplain || s.mysqlExplain || s.tiDbExplain ||
                           s.cockroachExplain || s.oceanBaseExplain || s.damengExplain || s.trinoExplain ||
                           s.vitessExplain || createAs || prepared || (c.dialect == Dialect::Trino && m.prepared), oracleSequenceSource);
      }
      if (m.ddl && m.ddl->spannerViewSecurity) validateSpannerViewQuery(c, m);
      if (c.dialect == Dialect::Derby && m.ddl && m.ddl->object == ObjectKind::View)
        validateDerbyPersistentTables(c, m.source - 1);
      if (m.vitessExplain && m.vitessExplain->executes()) {
        const auto &source = c.model.queries.at(m.source - 1);
        const bool writes = source.kind != StatementKind::Select;
        if (writes) {
          m.transactionEffect = TransactionEffect::Dynamic;
          if (m.vitessExplain->mode != VitessExplainMode::Trace && !m.vitessExplain->allowDml)
            c.report(DiagnosticCode::InvalidQueryShape, m.vitessExplain->origin,
                     "VEXPLAIN QUERIES and ALL require the EXECUTE_DML_QUERIES directive for writes");
        } else if (source.vitessSequence) {
          m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
        }
      }
      if (c.dialect == Dialect::GoogleSql && m.kind == StatementKind::Create && m.ddl &&
          m.ddl->object == ObjectKind::Table && c.model.queries.at(m.source - 1).googleSqlValueTable)
        c.report(DiagnosticCode::InvalidQueryShape, c.model.queries.at(m.source - 1).origin,
                 "GoogleSQL CREATE TABLE AS requires a named-column query result");
      if (c.dialect == Dialect::Trino && m.ddl && m.ddl->object == ObjectKind::Table && !m.ddl->columns.empty()) {
        const auto result = output(c.model.queries.at(m.source - 1));
        if (result.arityKnown && result.columns.size() != m.ddl->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, s.range, "Trino CREATE TABLE AS output alias count does not match the query");
      }
      if (oracleViewSource) {
        names.schema = originalSchema;
        retainOracleViewBindingDiagnostics(c, *m.ddl, sourceDiagnostics);
        validateOracleViewSource(c, *m.ddl, c.model.queries.at(m.source - 1));
      }
      if (m.mysqlExplain && m.mysqlExplain->schema) {
        names.database = m.context.database;
        names.schema = m.context.schema;
      }
      names.postgresPreparedParameters = outerParameters;
    }
    if (s.druidIngestion && m.source) {
      m.druidIngestion = *s.druidIngestion;
      auto &ingestion = *m.druidIngestion;
      ingestion.overwriteWhere = ids.at(ingestion.overwriteWhere);
      for (auto &key : ingestion.clusteredBy) key.expression = ids.at(key.expression);
      const auto &input = c.model.queries.at(m.source - 1);
      validateDruidIngestion(c, m, input, output(input));
    }
    if (s.oracleMultiInsert) {
      auto insert = std::make_shared<ModelOracleMultiInsert>();
      insert->first = s.oracleMultiInsert->first;
      auto sourceShape = output(c.model.queries.at(m.source - 1));
      const auto width = sourceShape.columns.size();
      const auto knownWidth = sourceShape.arityKnown;
      ModelTable input;
      input.pseudo = true;
      input.query = m.source;
      input.definition = std::make_shared<const TableDefinition>(std::move(sourceShape));
      const auto inputIndex = m.tables.size();
      m.tables.push_back(std::move(input));
      const Visible row{inputIndex};
      const auto scope = shapeForTables(m, row);
      for (const auto &written : s.oracleMultiInsert->branches) {
        checkStop(c);
        auto &branch = insert->branches.emplace_back();
        branch.condition = ids.at(written.condition);
        branch.fallback = written.fallback;
        branch.origin = written.origin;
        bind(m, branch.condition, row, false, ctes, outer, pendingQueries, scope);
        for (const auto &entry : written.targets) {
          checkStop(c);
          auto &target = branch.targets.emplace_back();
          target.table = qualified(c, entry.table);
          target.columns = qualified(c, entry.columns);
          target.origin = entry.origin;
          target.tableOrigin = entry.tableOrigin;
          const auto found = catalog ? catalog->findTable(names, target.table) : std::nullopt;
          if (found && found->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, entry.tableOrigin,
                     "Oracle multi-table INSERT destinations must be base tables");
          if (!found && catalog && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, entry.tableOrigin,
                     "multi-table INSERT destination is not in the supplied catalog");
          validateTargetColumns(target.columns, entry.columns, found ? &*found : nullptr, "INSERT");
          if (entry.values.empty() && !target.columns.empty() && knownWidth && target.columns.size() != width)
            c.report(DiagnosticCode::InvalidQueryShape, entry.origin,
                     "multi-table INSERT destination columns do not match the source SELECT width");
          for (auto value : entry.values) {
            const auto lowered = ids.at(value);
            bind(m, lowered, row, false, ctes, outer, pendingQueries, scope);
            target.values.push_back(lowered);
          }
        }
      }
      m.oracleMultiInsert = std::move(insert);
    }
    if (m.source && m.ddl && (!m.ddl->tableIndexes.empty() || m.ddl->lakehouseLayout || m.ddl->mppLayout ||
                             m.ddl->questDbTable || m.ddl->monetDbTable || m.ddl->teradataCtas ||
                             ((usesPartialCtasNames(c.options.extension) || m.ddl->netezzaTable || m.ddl->timesTenTable) &&
                              m.ddl->object == ObjectKind::Table))) {
      auto &table=m.tables.front();
      auto combined=*table.definition;
      const auto &sourceQuery = c.model.queries[m.source - 1];
      auto source = output(sourceQuery);
      if (m.ddl->teradataCtas) {
        const auto &ctas = *m.ddl->teradataCtas;
        if (m.ddl->globalTemporary && !m.ddl->withNoData)
          c.report(DiagnosticCode::InvalidQueryShape, ctas.dataOrigin,
                   "Teradata global temporary CTAS requires WITH NO DATA");
        if (ctas.tableSource && m.ddl->withNoData && !sourceQuery.tables.empty()) {
          const auto &definition = sourceQuery.tables.front().definition;
          if (definition && definition->sessionTemporary)
            c.report(DiagnosticCode::InvalidQueryShape, ctas.sourceOrigin,
                     "Teradata cannot copy a volatile source table with WITH NO DATA");
        }
      }
      if (usesPartialCtasNames(c.options.extension) || m.ddl->netezzaTable || m.ddl->timesTenTable ||
          m.ddl->teradataCtas) {
        const auto &declared = m.ddl->columns;
        if (source.arityKnown && declared.size() > source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "too many CTAS column names for the query width");
        if ((m.ddl->timesTenTable || m.ddl->teradataCtas) && source.arityKnown && !declared.empty() &&
            declared.size() < source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CTAS column names must match the source width");
        if (!source.arityKnown && declared.size() > source.columns.size())
          source.columns.resize(declared.size());
        for (std::size_t i = 0; i < std::min(declared.size(), source.columns.size()); ++i)
          source.columns[i].name = declared[i];
        if (m.ddl->teradataCtas && source.arityKnown && declared.size() == source.columns.size())
          source.complete = true;
        std::unordered_set<std::string_view> seen;
        for (std::size_t i = 0; i < source.columns.size(); ++i) {
          const auto &column = source.columns[i].name;
          if (column.empty() && m.ddl->teradataCtas && source.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, m.ddl->teradataCtas->sourceOrigin,
                     "Teradata CTAS expressions need an output alias or a target column name");
          if (!column.empty() && !seen.insert(column).second) {
            const auto range = i < declared.size() ? s.ddl->columns[i].range : m.origin;
            c.report(DiagnosticCode::DuplicateAlias, range, "duplicate CTAS output column: " + column);
          }
        }
      }
      chargeColumns(source.columns.size());
      std::set<std::string> known;
      const auto shapeKey = [&](const auto &column) {
        return isLakehouseSql(c.dialect) || c.dialect == Dialect::Exasol || c.dialect == Dialect::Netezza ||
            usesPartialCtasNames(c.options.extension) || c.dialect == Dialect::MonetDb
            ? column.name : asciiUpper(column.name);
      };
      for (const auto &column:combined.columns) known.insert(shapeKey(column));
      for (auto &column:source.columns)
        if (known.insert(shapeKey(column)).second) combined.columns.push_back(std::move(column));
      combined.complete=source.complete;
      combined.arityKnown=source.arityKnown;
      table.definition=std::make_shared<const TableDefinition>(std::move(combined));
    }
    if (m.source && m.ddl && m.ddl->snowflakeDynamicTable) {
      const auto &dynamic = *m.ddl->snowflakeDynamicTable;
      const auto &source = c.model.queries.at(m.source - 1);
      const auto shape = output(source);
      const auto &declared = m.ddl->columns;
      std::unordered_set<std::string_view> seen;
      if (declared.empty()) {
        for (const auto &column : shape.columns) {
          checkStop(c);
          if (column.name.empty()) {
            if (shape.arityKnown)
              c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                       "Snowflake dynamic table expressions need output names or an explicit column list");
          } else if (!seen.insert(column.name).second) {
            c.report(DiagnosticCode::DuplicateAlias, source.origin,
                     "duplicate Snowflake dynamic table output column: " + column.name);
          }
        }
      } else {
        if (shape.arityKnown && declared.size() != shape.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, dynamic.origin,
                   "Snowflake dynamic table column list must match the query width");
        for (std::size_t i = 0; i < declared.size(); ++i) {
          checkStop(c);
          if (!seen.insert(declared[i]).second)
            c.report(DiagnosticCode::DuplicateAlias, s.ddl->columns[i].range,
                     "duplicate Snowflake dynamic table output column: " + declared[i]);
        }
      }
      if (dynamic.lag && dynamic.lag->seconds) {
        for (const auto &relation : source.tables) {
          checkStop(c);
          if (!relation.definition || !relation.definition->snowflakeDynamicTable) continue;
          const auto &upstream = *relation.definition->snowflakeDynamicTable;
          if (upstream.lag && upstream.lag->seconds && *dynamic.lag->seconds < *upstream.lag->seconds)
            c.report(DiagnosticCode::InvalidQueryShape, dynamic.lag->origin,
                     "Snowflake dynamic table target lag cannot be shorter than its upstream dynamic table target lag");
        }
      }
    }
    if (m.kind == StatementKind::Truncate && c.dialect == Dialect::Snowflake && m.ddl && catalog) {
      for (std::size_t i = 0; i < m.ddl->names.size(); ++i) {
        checkStop(c);
        const auto relation = catalog->findTable(names, m.ddl->names[i]);
        if (relation && relation->snowflakeDynamicTable)
          c.report(DiagnosticCode::InvalidQueryShape, s.ddl->names[i].back().range,
                   "Snowflake dynamic tables cannot be truncated");
      }
    }
    if (m.source && m.ddl && m.ddl->drillTable) {
      const auto shape = output(c.model.queries[m.source - 1]);
      validateDrillCtas(c, m, shape);
    }
    if (c.options.extension == SqlExtension::Athena && m.source && m.kind == StatementKind::Create &&
        m.ddl && m.ddl->object == ObjectKind::Table && m.ddl->trino)
      validateAthenaCtas(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.source && m.athenaUnload)
      validateAthenaUnload(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.ddl && m.ddl->yellowbrickLayout) {
      TableDefinition shape;
      if (m.source) {
        shape = output(c.model.queries.at(m.source - 1));
      } else {
        for (const auto &column : m.ddl->definitions) {
          checkStop(c);
          shape.columns.push_back(declaredColumn(column, activeProfile()));
        }
      }
      validateYellowbrickLayout(c, m, std::move(shape));
    }
    if (m.source && m.ddl && m.ddl->verticaProjection)
      validateVerticaProjection(m, c.model.queries.at(m.source - 1));
    if (m.source && m.ddl && m.ddl->sapAseSelectInto) {
      const auto &into = *m.ddl->sapAseSelectInto;
      auto definition = output(c.model.queries.at(m.source - 1));
      if (catalog && catalog->findTable(names, m.ddl->name))
        c.report(DiagnosticCode::DuplicateAlias, into.origin, "SAP ASE SELECT INTO destination already exists");
      std::unordered_set<std::string> columns;
      for (const auto &column : definition.columns) {
        checkStop(c);
        if (column.name.empty()) {
          if (definition.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, into.origin, "SAP ASE SELECT INTO requires named output columns");
        } else if (!columns.insert(c.options.sqlServerCaseSensitiveIdentifiers.value_or(false)
                       ? column.name : asciiUpper(column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, into.origin,
                   "duplicate SAP ASE SELECT INTO output column: " + column.name);
      }
      m.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(definition));
    }
    if (m.source && m.ddl && isEmbeddedJavaSql(c.dialect) &&
        m.kind == StatementKind::Create && m.ddl->object == ObjectKind::Table &&
        !m.ddl->columns.empty()) {
      const auto shape = output(c.model.queries[m.source - 1]);
      if (shape.arityKnown && shape.columns.size() != m.ddl->columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CREATE TABLE AS column list does not match the query width");
      std::set<std::string_view> seen;
      for (const auto &column : m.ddl->columns)
        if (!seen.insert(column).second)
          c.report(DiagnosticCode::DuplicateAlias, m.origin, "duplicate CREATE TABLE AS output column: " + column);
    }
    if (m.source && m.ddl && m.ddl->materializeView) {
      const auto &view = *m.ddl->materializeView;
      const auto shape = output(c.model.queries[m.source - 1]);
      const auto &declared = m.ddl->columns;
      const auto checkColumns = [&](const auto &columns) {
        std::set<std::string_view> seen;
        for (const auto &column : columns) {
          checkStop(c);
          if (!seen.insert(column.name).second)
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "duplicate Materialize view option column: " + column.name);
          const bool listed = declared.empty()
              ? std::any_of(shape.columns.begin(), shape.columns.end(), [&](const auto &c) { return c.name == column.name; })
              : std::find(declared.begin(), declared.end(), column.name) != declared.end();
          if (!listed && (!declared.empty() || shape.complete))
            c.report(DiagnosticCode::UnknownColumn, column.origin, "unknown Materialize view output column: " + column.name);
        }
      };
      if (!declared.empty() && shape.arityKnown && declared.size() != shape.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Materialize view column list does not match the query width");
      checkColumns(view.assertNotNull);
      checkColumns(view.partitionBy);
    }
    std::optional<std::size_t> insertSourceWidth;
    if (m.mysqlLoadData && m.target && m.target->definition && m.target->definition->complete) {
      // MySQL permits repeated input columns. Each occurrence consumes a
      // field, and the later value wins.
      for (std::size_t i = 0; i < m.columns.size(); ++i) {
        checkStop(c);
        if (std::none_of(m.target->definition->columns.begin(), m.target->definition->columns.end(),
                        [&](const auto &column) { return columnEquals(column.name, m.columns[i]); }))
          c.report(DiagnosticCode::UnknownColumn, s.columns[i].range,
                   "unknown LOAD DATA target column: " + m.columns[i]);
      }
    }
    if ((m.kind == StatementKind::Insert && !m.druidIngestion && !m.couchbaseInsert) || m.h2MergeKeys) {
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto label = m.h2MergeKeys ? "MERGE" : m.firebirdUpsert ? "UPDATE OR INSERT" : "INSERT";
      validateTargetColumns(m.columns, s.columns, definition, label);
      if (c.options.extension == SqlExtension::Babelfish && definition) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const auto rowversion = std::any_of(definition->columns.begin(), definition->columns.end(),
              [&](const auto &column) {
                return columnEquals(column.name, name) && column.sqlType && column.sqlType->flavor == "rowversion";
              });
          if (rowversion)
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "Babelfish INSERT cannot explicitly write a ROWVERSION column: " + name);
        }
      }
      if (c.dialect == Dialect::Flink && definition)
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          if (std::any_of(definition->columns.begin(), definition->columns.end(),
                          [&](const auto &column) { return column.name == name && !column.writable; }))
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "Flink INSERT cannot write computed or virtual metadata column: " + name);
        }
      if (c.dialect == Dialect::KsqlDb && m.insertSource == InsertSource::Values) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const bool readOnly = name == "ROWPARTITION" || name == "ROWOFFSET" ||
              (definition && std::any_of(definition->columns.begin(), definition->columns.end(),
                  [&](const auto &column) { return column.name == name && !column.hidden && !column.writable; }));
          if (readOnly)
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "ksqlDB INSERT VALUES cannot write metadata column: " + name);
        }
      }
      if (c.dialect == Dialect::H2 && definition && !m.rows.empty())
        validateH2GeneratedValueRows(m, *definition);
      if (c.dialect == Dialect::HsqlDb && definition && !m.rows.empty())
        validateHsqlDbInsertPeriodValues(m, *definition);
      if (m.firebirdUpsert)
        validateFirebirdUpsert(m, s, definition);
      if (m.nativeUpsert && definition && definition->primaryKeyKnown) {
        if (m.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey && definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   "SAP HANA WITH PRIMARY KEY needs a primary key on the target");
        if (!m.columns.empty() && m.nativeUpsert->mode != NativeUpsertMode::Phoenix)
          for (const auto &key : definition->primaryKey) {
            checkStop(c);
            if (std::none_of(m.columns.begin(), m.columns.end(),
                            [&](const auto &column) { return columnEquals(column, key); }))
              c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                       "UPSERT must supply the target primary key column: " + key);
          }
      }
      if (m.h2MergeKeys) {
        validateTargetColumns(*m.h2MergeKeys, *s.h2MergeKeys, definition, "MERGE KEY");
        if (m.h2MergeKeys->empty() && definition && definition->primaryKeyKnown &&
            definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   m.h2Replace ? "H2 REPLACE requires a primary key on the target"
                               : "H2 MERGE without KEY requires a primary key on the target");
        if (!m.columns.empty() && !m.rows.empty()) {
          const auto *keys = m.h2MergeKeys->empty()
              ? definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr
              : &*m.h2MergeKeys;
          if (keys)
            for (const auto &key : *keys)
              if (std::none_of(m.columns.begin(), m.columns.end(),
                              [&](const auto &column) { return columnEquals(column, key); }))
                c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                         "H2 MERGE key must be included in the value columns: " + key);
        }
      }
      const auto validateWidth = [&](std::size_t supplied, SourceRange origin) {
        if (m.h2MergeKeys && definition && definition->complete && definition->arityKnown) {
          if (supplied != definition->columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "H2 MERGE row width must match the target column count");
        } else {
          validateImplicitInsertWidth(m, supplied, origin);
        }
      };
      for (const auto &row : m.rows) {
        const auto location=row.empty()?m.origin:SourceRange{
            m.expressions.at(row.front()).origin.begin,m.expressions.at(row.back()).origin.end};
        if (!m.rows.empty() && row.size()!=m.rows.front().size())
          c.report(DiagnosticCode::InvalidQueryShape,location,"VALUES row widths differ");
        if (!m.columns.empty() && row.size()!=m.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, location, std::string(label) + " column/value counts differ");
      }
      if (m.source) {
        const auto &source = c.model.queries[m.source - 1];
        const auto sourceOutput = output(source);
        if (sourceOutput.arityKnown) {
          insertSourceWidth = sourceOutput.columns.size();
          if (!m.columns.empty() && m.columns.size() != sourceOutput.columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                     std::string(label) + " column/source query counts differ");
          else if (m.columns.empty())
            validateWidth(sourceOutput.columns.size(), source.origin);
        }
      } else if (m.columns.empty() && !m.rows.empty()) {
        const auto &row = m.rows.front();
        if (!row.empty())
          validateWidth(row.size(),
              {m.expressions[row.front()].origin.begin, m.expressions[row.back()].origin.end});
      }
    }
    const bool couchbaseQuery = c.dialect == Dialect::CouchbaseSql && m.kind == StatementKind::Select;
    if (couchbaseQuery)
      bindCouchbaseDeclarations(m, visible, ctes, outer, pendingQueries, visibleShape);
    for (auto &p : m.projections) {
      resolveTrinoProjection(m, p, visible);
      bind(m, p.expression, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      if (c.dialect == Dialect::MariaDB && m.context.environment == SemanticEnvironment::Sql &&
          m.expressions.at(p.expression).kind == ExprKind::Row)
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(p.expression).origin,
                 "a MariaDB SELECT output requires a scalar value at each position");
      if (m.context.redshiftSuperSettings && (p.alias.empty() || p.implicitAlias)) {
        const auto *path = &m.expressions.at(p.expression);
        while (path->kind == ExprKind::Subscript && path->value != ".")
          path = &m.expressions.at(path->operands.front());
        if (path->redshiftSuperColumnParts || (path->kind == ExprKind::Subscript && path->value == ".")) {
          const auto name = path->redshiftSuperColumnParts ? path->name.back() :
              m.expressions.at(path->operands.back()).value;
          p.alias = canonicalIdentifier(c.dialect, name, m.context.redshiftSuperSettings->caseSensitiveIdentifiers);
          p.implicitAlias = true;
        }
      }
      bindCompositeProjection(m, p);
      for (const auto &replacement : p.replacements)
        bind(m, replacement.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (s.googleSqlValueTable)
      m.googleSqlValueTable = googleSqlValueFields(m, *s.googleSqlValueTable, visible, *visibleShape);
    if (c.dialect == Dialect::GoogleSql && m.kind == StatementKind::Select && m.distinct && !m.from)
      c.report(DiagnosticCode::InvalidQueryShape, s.range, "GoogleSQL SELECT DISTINCT requires FROM");
    if (m.sqlServerOutput && isSqlServerJsonOutput(m.sqlServerOutput->mode))
      validateJsonOutputNames(m);
    for (const auto &window : m.namedWindows)
      for (auto key : window.keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.prewhere, visible, false, ctes, outer, pendingQueries, visibleShape);
    const bool sqlAnywhereAliases = c.dialect == Dialect::SqlAnywhere && m.kind == StatementKind::Select;
    if (!couchbaseQuery)
      bind(m, m.where, visible, sqlAnywhereAliases, ctes, outer, pendingQueries,
           visibleShape, 1, false, sqlAnywhereAliases);
    if (m.teradataSample)
      for (const auto &group : m.teradataSample->groups)
        bind(m, group.predicate, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.exasolSkyline) {
      for (const auto &term : m.exasolSkyline->terms)
        bind(m, term.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto key : m.exasolSkyline->partitionBy)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.sqlServerCreateStatistics)
      bind(m, m.sqlServerCreateStatistics->filter, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.postgresStatistics) {
      for (const auto &element : m.postgresStatistics->elements)
        bind(m, element.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      validatePostgresStatistics(c, m);
    }
    if (m.mysqlHandler && m.mysqlHandler->action == MySqlHandlerAction::Read)
      for (const auto &value : m.expressions) {
        if (value.kind != ExprKind::Call || value.value == "KEYWORD" ||
            builtinOperator(c.dialect, value.name, value.nameQuoted, value.argumentCount())) continue;
        if (value.name.size() > 1 ||
            (catalog && catalog->current() && !catalog->findRoutines(names, value.name, false).empty()))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "HANDLER READ does not allow stored functions");
      }
    if (m.rowPolicy)
      bind(m, m.rowPolicy->check, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.hierarchy) {
      bind(m, m.hierarchy->startWith, visible, false, ctes, outer, pendingQueries, visibleShape);
      bind(m, m.hierarchy->connectBy, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.qualify, visible, true, ctes, outer, pendingQueries, visibleShape,
         1, false, c.dialect == Dialect::H2 || isWarehouseSql(c.dialect) || isLakehouseSql(c.dialect) ||
             c.dialect == Dialect::Snowflake || c.dialect == Dialect::Teradata ||
             c.dialect == Dialect::Pinot || c.dialect == Dialect::Exasol ||
             c.options.extension == SqlExtension::Redshift ||
             c.options.extension == SqlExtension::FabricWarehouse);
    if (m.qualify && c.options.extension == SqlExtension::FabricWarehouse) {
      std::vector<ExprId> pending{m.qualify};
      std::vector<bool> seen(m.expressions.size());
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        if (!id || seen[id]) continue;
        seen[id] = true;
        const auto &expression = m.expressions[id];
        if (expression.outputColumn && !lookup(Frame{&m, visible, visibleShape}, expression).bindings.empty())
          c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                   "Fabric Warehouse QUALIFY alias conflicts with an input column");
        pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
      }
    }
    if (m.tdengineWindow) {
      for (const auto key : m.tdengineWindow->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto value : m.tdengineWindow->fillValues)
        bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (m.questDbLatest) {
      bind(m, m.questDbLatest->timestamp, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (auto key : m.questDbLatest->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.questDbSample)
      for (const auto &fill : m.questDbSample->fill)
        // QuestDB 9.1 retains the PREV argument in the syntax and uses the current slot for interpolation.
        if (fill.kind == QuestDbFillKind::Value)
          bind(m, fill.value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    bind(m, m.systemTime, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    if (m.limitBy) {
      bind(m, m.limitBy->count, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      bind(m, m.limitBy->offset, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      for (auto key : m.limitBy->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape);
      for (const auto &item : m.limitBy->order)
        bind(m, item.expression, visible, true, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.verticaProjectionSegmentation, visible, true, ctes, outer, pendingQueries,
         visibleShape, 1, false, true);
    const bool mysqlAliases = isMySqlDialect(c.dialect);
    const bool expressionAliases = mysqlAliases || sqlAnywhereAliases || c.dialect == Dialect::SQLite ||
        isWarehouseSql(c.dialect) || isLakehouseSql(c.dialect) || c.dialect == Dialect::Snowflake ||
        isDataFusionSql(c.dialect) || c.dialect == Dialect::Vertica;
    const bool oracleGroupingAliases =
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    const bool oracleGroupingPositions = m.context.oracleGroupByPositionEnabled &&
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available;
    if (c.dialect == Dialect::Oracle && m.kind == StatementKind::Select &&
        (m.groupByAll || (oracleGroupingPositions && !m.groupBy.empty())))
      expandOracleGroupingWildcards(m, visible, *visibleShape);
    const bool starOutput = std::any_of(
        m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return m.expressions[p.expression].kind == ExprKind::Star || p.compositeFields;
        });
    std::optional<std::size_t> outputWidth;
    if (m.hasCompositeExpansion) {
      outputWidth = 0;
      for (const auto &p : m.projections) {
        if (p.compositeFields ? !p.compositeFields->arityKnown :
                               m.expressions.at(p.expression).kind == ExprKind::Star) {
          outputWidth.reset();
          break;
        }
        *outputWidth += p.compositeFields ? p.compositeFields->columns.size() : 1;
      }
    }
    if (m.mySqlQueryGroup && m.tables.front().definition && m.tables.front().definition->arityKnown)
      outputWidth = m.tables.front().definition->columns.size();
    const bool h2GroupByPosition = m.h2ActiveMode == SqlExtension::H2Postgres ||
                                   (m.h2ActiveMode && h2MySqlFamilyMode(*m.h2ActiveMode));
    auto ordinal = [&](ExprId id, bool positions, const char *clause, bool h2Group = false) {
      auto &e = m.expressions[id];
      const auto &literal = h2Group && e.kind == ExprKind::Unary && (e.value == "+" || e.value == "-") &&
          e.operands.size() == 1 ? m.expressions.at(e.operands.front()) : e;
      const bool integer =
          literal.kind == ExprKind::Number && !literal.value.empty() &&
          literal.value.find_first_not_of("0123456789") == std::string::npos;
      if (c.dialect == Dialect::PostgreSQL) {
        if ((e.kind == ExprKind::Number && !integer) ||
            e.kind == ExprKind::String || e.kind == ExprKind::Boolean ||
            e.kind == ExprKind::Null) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string("non-integer constant in ") + clause);
          return;
        }
        if (e.kind == ExprKind::Unary && e.value == "-" &&
            e.operands.size() == 1 &&
            m.expressions[e.operands[0]].kind == ExprKind::Number) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
      }
      if (!positions || !integer)
        return;
      try {
        auto number = std::stoull(literal.value);
        if (!number || (h2Group && e.kind == ExprKind::Unary && e.value == "-") || (!starOutput && number > m.projections.size()) ||
            (outputWidth && number > *outputWidth)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
        // '*' expands to an output shape that need not have one projection
        // node per column. Keep that case unresolved instead of guessing.
        if (!starOutput)
          e.outputColumn = std::size_t(number - 1);
        else if (c.dialect == Dialect::Trino && m.hasCompositeExpansion && outputWidth) {
          for (std::size_t index = 0; index < m.projections.size(); ++index) {
            const auto &fields = m.projections[index].compositeFields;
            const auto width = fields ? fields->columns.size() : 1;
            if (number <= width) {
              e.outputColumn = index;
              e.expandedOutputField = fields ? std::uint32_t(number) : 0;
              break;
            }
            number -= width;
          }
        }
      } catch (const std::out_of_range &) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 std::string(clause) + " position is outside the SELECT list");
      }
    };
    if (m.kind == StatementKind::Select) {
      for (auto id : m.groupBy) {
        if (!oracleGroupingPositions) {
          ordinal(id, mysqlAliases || c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SQLite ||
                       isDataFusionSql(c.dialect) || h2GroupByPosition, "GROUP BY", h2GroupByPosition);
          continue;
        }
        if (const auto position = oracleGroupingPosition(m, id)) {
          auto &key = m.expressions.at(id);
          if (*position == std::numeric_limits<std::size_t>::max())
            c.report(DiagnosticCode::UnsupportedSyntax, key.origin, "cannot resolve this Oracle GROUP BY position exactly");
          else if (!*position || (!starOutput && *position > m.projections.size()))
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "GROUP BY position is outside the SELECT list");
          else if (!starOutput)
            key.outputColumn = *position - 1;
        }
      }
      for (const auto &order : m.orderBy)
        ordinal(order.expression, !couchbaseQuery, "ORDER BY");
      if (c.dialect == Dialect::PostgreSQL)
        for (const auto key : m.distinctOn)
          ordinal(key, true, "DISTINCT ON");
    }
    if (!couchbaseQuery)
      for (auto id : m.groupBy)
        bind(m, id, visible,
             oracleGroupingAliases || expressionAliases || c.dialect == Dialect::PostgreSQL, ctes, outer,
             pendingQueries, visibleShape, 1, true, expressionAliases);
    if (m.ksqlQuery && m.ksqlQuery->partition)
      for (const auto key : m.ksqlQuery->partition->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.having, visible, oracleGroupingAliases || expressionAliases, ctes, outer, pendingQueries,
         visibleShape, 1, true, true, mysqlAliases);
    if (m.qualify && !m.orderBy.empty() && c.options.extension == SqlExtension::StarRocks) {
      // StarRocks applies QUALIFY in a wrapper query. Its ORDER BY can see
      // projected names, but cannot see the inner relation qualifiers.
      auto definition = output(m);
      definition.name = "__QUALIFY__TABLE";
      const auto &filter = m.expressions[m.qualify];
      definition.columns.push_back({"__QUALIFY__VALUE", m.expressions[filter.operands.front()].type});
      ModelTable wrapper;
      wrapper.name = {definition.name};
      wrapper.alias = definition.name;
      wrapper.pseudo = true;
      wrapper.definition = std::make_shared<const TableDefinition>(std::move(definition));
      const Visible orderScope{m.tables.size()};
      m.scope.tables.push_back({wrapper.alias, m.tables.size()});
      m.tables.push_back(std::move(wrapper));
      const auto orderShape = shapeForTables(m, orderScope);
      for (const auto &o : m.orderBy)
        bind(m, o.expression, orderScope, false, ctes, outer, pendingQueries, orderShape);
    } else {
      for (const auto &o : m.orderBy)
        bind(m, o.expression, visible, true, ctes, outer, pendingQueries,
             visibleShape, 1, false, expressionAliases || c.dialect == Dialect::Exasol);
    }
    bind(m, m.cubridOrderFilter, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindFill(visible, outer, visibleShape);
    if (m.sparkPartitioning) {
      for (const auto key : m.sparkPartitioning->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
      for (const auto &key : m.sparkPartitioning->localOrder)
        bind(m, key.expression, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
    }
    for (const auto key : m.distinctOn)
      bind(m, key, visible, !m.irisDistinctBy, ctes, outer, pendingQueries, visibleShape);
    for (std::size_t i = 0; i < m.relations.size(); ++i)
      if (m.relations[i].condition) {
        auto scope = relationLeaves(m, RelationId(i + 1), [&] { checkStop(c); });
        bind(m, m.relations[i].condition, scope, false, ctes, outer,
             pendingQueries, shapes[i]);
      }
    for (const auto &target : m.deleteTargets)
      if (std::none_of(m.tables.begin(), m.tables.end(), [&](const auto &t) {
            return (t.name == target && !(isMySqlDialect(c.dialect) && !t.alias.empty())) ||
                   (target.size() == 1 && !t.alias.empty() &&
                    t.alias == target.front());
          }))
        c.report(DiagnosticCode::UnknownTable, s.range,
                 "DELETE target is not present in FROM/JOIN");
    const Visible targetVisible =
        m.targetTable ? Visible{*m.targetTable} : Visible{};
    const auto targetShape = shapeForTables(m, targetVisible);
    const bool derbyMerge = c.dialect == Dialect::Derby && m.kind == StatementKind::Merge;
    auto bindAssignments =
        [&](const std::vector<Assignment> &assignments, const Visible &rhsScope,
            std::shared_ptr<const Shape> rhsShape, bool multi) {
          std::vector<std::pair<std::string,bool>> assignedColumns;
          const bool strictAssignments = c.dialect == Dialect::PostgreSQL ||
                                         c.dialect == Dialect::Oracle ||
                                         c.dialect == Dialect::SQLServer ||
                                         derbyMerge ||
                                         (c.dialect == Dialect::Db2 && m.kind == StatementKind::Merge);
          for (const auto &a : assignments) {
            if (a.sqlServerVariable) {
              const auto &variable = m.expressions.at(a.sqlServerVariable);
              // A read can be an external parameter. A DML destination must
              // name a writable scalar in the current batch or procedure.
              if (!variable.localSymbol && !variable.sqlServerScalar && !names.sqlServerScalarsComplete)
                resolveSqlServerScalar(variable.value, variable.origin, true);
              bind(m, a.sqlServerVariable, {}, false, ctes, outer, pendingQueries, {});
            }
            for (std::size_t i=0;i<a.targets.size();++i) {
              const auto e=a.targets[i];
              const auto &destination=m.expressions[e];
              const bool partial=destination.kind==ExprKind::Subscript;
              const auto root=partial?destination.operands.front():e;
              auto &targetName = m.expressions[root].name;
              std::vector<std::string> writtenName;
              if (derbyMerge && targetName.size() > 1) {
                // Derby resolves a MERGE assignment on the target using the
                // final column name, independent of its written qualifier.
                writtenName = std::move(targetName);
                targetName = {writtenName.back()};
              }
              m.expressions[root].localSymbol = 0;
              bind(m, root, multi ? visible : targetVisible, false, ctes, outer,
                   pendingQueries, multi ? visibleShape : targetShape);
              if (!writtenName.empty()) targetName = std::move(writtenName);
              if (partial) {
                for (auto part=std::next(destination.operands.begin());part!=destination.operands.end();++part)
                  bind(m,*part,rhsScope,false,ctes,outer,pendingQueries,rhsShape);
                const auto &assigned=m.expressions[a.value];
                const auto &value=assigned.kind==ExprKind::Row && assigned.operands.size()==a.targets.size()
                    ?m.expressions[assigned.operands[i]]:assigned;
                if (value.kind==ExprKind::Default)
                  c.report(DiagnosticCode::InvalidQueryShape,value.origin,
                           "DEFAULT is unavailable for a subscripted assignment");
              }
              const auto &target = m.expressions[root];
              if (c.options.extension == SqlExtension::Babelfish && target.binding &&
                  target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                const auto &definition = m.tables[target.binding->table].definition;
                if (definition && target.binding->column < definition->columns.size()) {
                  const auto &column = definition->columns[target.binding->column];
                  if (column.sqlType && column.sqlType->flavor == "rowversion")
                    c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                             "Babelfish UPDATE cannot write a ROWVERSION column: " + column.name);
                }
              }
              if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
                const ColumnDefinition *column = nullptr;
                if (target.binding && target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                  const auto &definition = m.tables[target.binding->table].definition;
                  if (definition && target.binding->column < definition->columns.size())
                    column = &definition->columns[target.binding->column];
                }
                validateSqlServerXmlModify(column ? column->sqlType.get() : nullptr,
                                           column ? column->type : ValueType::Unknown, target.origin);
              }
              if(m.kind==StatementKind::TriggerSet && !outer.empty() &&
                 outer.back().query->trigger && target.name.size()==2 &&
                 asciiUpper(target.name.front())=="NEW") {
                const auto &trigger=*outer.back().query->trigger;
                if(trigger.timing!=TriggerTiming::Before || trigger.event==TriggerEvent::Delete)
                  c.report(DiagnosticCode::InvalidQueryShape,target.origin,
                           "SET NEW is only valid in a BEFORE INSERT or BEFORE UPDATE trigger");
              }
              if (strictAssignments && !target.name.empty()) {
                if (std::any_of(assignedColumns.begin(), assignedColumns.end(),
                                [&](const auto &previous) {
                                  return (!partial || !previous.second) && columnEquals(previous.first,target.name.back());
                                }))
                  c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                           "target column is assigned more than once in the "
                           "same SET clause");
                assignedColumns.emplace_back(target.name.back(),partial);
              }
            }
            bind(m, a.value, rhsScope, false, ctes, outer, pendingQueries,
                 rhsShape, std::max<std::size_t>(1, a.targets.size()));
          }
        };
    const auto bindPortion = [&](const std::optional<Db2BusinessPortion> &portion,
                                 const std::vector<Assignment> &assignments, const Visible &scope,
                                 const std::shared_ptr<const Shape> &relationShape) {
      if (!portion) return;
      bind(m, portion->from, scope, false, ctes, outer, pendingQueries, relationShape);
      bind(m, portion->to, scope, false, ctes, outer, pendingQueries, relationShape);
      validateDb2BusinessPortion(c, m, *portion, assignments);
    };
    if (m.kind == StatementKind::Merge) {
      bind(m, m.mergeOn, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      Visible sourceVisible;
      for (auto table : visible)
        if (!m.targetTable || table != *m.targetTable)
          sourceVisible.push_back(table);
      const auto sourceShape = shapeForTables(m, sourceVisible);
      const auto disallowDerbyMergeAggregates = [&](ExprId root) {
        if (!root) return;
        std::vector<ExprId> remaining{root};
        while (!remaining.empty()) {
          checkStop(c);
          const auto &value = m.expressions.at(remaining.back());
          remaining.pop_back();
          if (value.kind == ExprKind::Call) {
            const auto builtin = builtinOperator(Dialect::Derby, value.name, value.nameQuoted, value.operands.size());
            if (value.routineKind == RoutineKind::Aggregate ||
                (!value.routineResolved && builtin && builtin->kind == RoutineKind::Aggregate))
              c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                       "Derby MERGE does not accept an aggregate expression in this clause");
          }
          remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
        }
      };
      if (derbyMerge && m.target && sourceVisible.size() == 1) {
        disallowDerbyMergeAggregates(m.mergeOn);
        const auto &sourceTable = m.tables.at(sourceVisible.front());
        const auto &target = *m.target;
        const auto visibleName = [](const ModelTable &table) {
          return !table.alias.empty() ? table.alias : table.name.back();
        };
        if (visibleName(sourceTable) == visibleName(target))
          c.report(DiagnosticCode::DuplicateAlias, sourceTable.sourceNameOrigin,
                   "Derby MERGE source and target must have different correlation names");
        const auto checkRelation = [&](const ModelTable &table, const bool source) {
          if (table.definition && table.definition->kindKnown && table.definition->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                     source ? "Derby MERGE source must be a base table or table function"
                            : "Derby MERGE target must be a base table");
        };
        checkRelation(sourceTable, true);
        checkRelation(target, false);
      }
      for (std::size_t i = 0; i < m.mergeClauses.size(); ++i) {
        const auto &clause = m.mergeClauses[i];
        const auto &branchVisible =
            derbyMerge || clause.match == MergeMatch::Matched ? visible
            : clause.match == MergeMatch::NotMatchedTarget ? sourceVisible
                                                           : targetVisible;
        const auto branchShape =
            derbyMerge || clause.match == MergeMatch::Matched ? visibleShape
            : clause.match == MergeMatch::NotMatchedTarget ? sourceShape
                                                           : targetShape;
        bind(m, clause.condition, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        bind(m, clause.deleteWhere, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        if (clause.db2Signal)
          bind(m, clause.db2Signal->message, branchVisible, false, ctes, outer,
               pendingQueries, branchShape);
        bindAssignments(clause.assignments, branchVisible, branchShape, false);
        bindPortion(clause.db2BusinessPortion, clause.assignments, branchVisible, branchShape);
        for (auto id : clause.values)
          bind(m, id, branchVisible, false, ctes, outer, pendingQueries,
               branchShape);
        if (derbyMerge) {
          disallowDerbyMergeAggregates(clause.condition);
          for (const auto &assignment : clause.assignments) disallowDerbyMergeAggregates(assignment.value);
          for (const auto value : clause.values) disallowDerbyMergeAggregates(value);
        }
        if (derbyMerge && clause.match == MergeMatch::NotMatchedTarget && m.targetTable) {
          auto remaining = clause.values;
          if (clause.condition) remaining.push_back(clause.condition);
          while (!remaining.empty()) {
            checkStop(c);
            const auto &value = m.expressions.at(remaining.back());
            remaining.pop_back();
            const auto target = *m.targetTable;
            bool targetReference = value.binding && value.binding->scope == m.id && value.binding->table == target;
            if (!value.binding && value.kind == ExprKind::Name && value.name.size() > 1) {
              const std::vector<std::string> qualifier(value.name.begin(), value.name.end() - 1);
              targetReference = matchesTable(m, target, qualifier);
            }
            if (targetReference)
              c.report(DiagnosticCode::UnknownColumn, value.origin,
                       "Derby MERGE WHEN NOT MATCHED cannot refer to the target row");
            remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
          }
        }
        validateTargetColumns(clause.columns,s.mergeClauses[i].columns,
                              m.target?m.target->definition.get():nullptr,"MERGE INSERT");
        if (clause.action == MergeAction::Insert && !clause.defaultValues && clause.columns.empty())
          validateImplicitInsertWidth(m, clause.values.size(), clause.origin);
      }
      if (c.dialect == Dialect::Oracle && m.targetTable) {
        std::set<std::string> keys;
        std::vector<ExprId> pending{m.mergeOn};
        std::set<ExprId> seen;
        while (!pending.empty()) {
          const auto id = pending.back();
          pending.pop_back();
          if (!seen.insert(id).second)
            continue;
          const auto &e = m.expressions.at(id);
          if (e.kind == ExprKind::Name && !e.name.empty()) {
            bool target = e.binding && e.binding->scope == m.id &&
                          e.binding->table == *m.targetTable;
            if (!e.binding && e.name.size() == 2 && m.target)
              target =
                  e.name[0] == (m.target->alias.empty() ? m.target->name.back()
                                                        : m.target->alias);
            if (target)
              keys.insert(e.name.back());
          }
          pending.insert(pending.end(), e.operands.begin(), e.operands.end());
        }
        for (const auto &clause : m.mergeClauses)
          for (const auto &a : clause.assignments)
            for (auto id : a.targets) {
              const auto &e = m.expressions.at(id);
              if (!e.name.empty() && keys.count(e.name.back()))
                c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                         "Oracle MERGE cannot update a target column "
                         "referenced by ON");
            }
      }
    }
    bindAssignments(
        m.assignments, m.kind == StatementKind::Insert ? Visible{} : visible,
        m.kind == StatementKind::Insert ? std::make_shared<const Shape>()
                                        : visibleShape,
        s.targetInTables && s.kind == StatementKind::Update);
    bindPortion(m.db2BusinessPortion, m.assignments, targetVisible, targetShape);
    for (const auto &row : m.rows)
      for (auto e : row)
        bind(m, e, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
    if (!m.couchbaseUpdates.empty())
      bindCouchbaseUpdates(m, targetVisible, ctes, outer, pendingQueries, targetShape);
    if (m.couchbaseInsert && m.couchbaseInsert->key)
      bindCouchbaseInsertSource(m, ctes, outer, pendingQueries);
    std::optional<std::size_t> excludedTable;
    for (std::size_t i = 0; i < m.conflicts.size(); ++i) {
      checkStop(c);
      auto &arm = m.conflicts[i];
      for (const auto &target : arm.targets)
        bind(m, target.expression, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      bind(m, arm.targetWhere, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      Visible conflictVisible = targetVisible;
      auto conflictShape = targetShape;
      const bool openGaussExcluded = c.options.extension == SqlExtension::OpenGauss &&
          arm.action == ConflictClause::Action::DuplicateKey && c.options.openGaussMode != OpenGaussMode::MySql;
      if ((arm.action == ConflictClause::Action::Update || arm.action == ConflictClause::Action::Select ||
           openGaussExcluded) && m.target) {
        // SQLite gives a target explicitly named or aliased excluded priority
        // over the proposed row of the same name.
        const auto &targetName = m.target->alias.empty() ? m.target->name.back() : m.target->alias;
        if (c.dialect != Dialect::SQLite || asciiUpper(targetName) != "EXCLUDED") {
          if (!excludedTable) {
            auto excluded = *m.target;
            excluded.name = {"excluded"};
            excluded.alias = "excluded";
            excluded.pseudo = true;
            excludedTable = m.tables.size();
            m.scope.tables.push_back({excluded.alias, *excludedTable});
            m.tables.push_back(std::move(excluded));
          }
          arm.incomingTable = excludedTable;
          conflictVisible.push_back(*excludedTable);
        }
      }
      if (!arm.rowAlias.empty() && m.target) {
        if (relationEquals(arm.rowAlias, m.target->name.back()))
          c.report(DiagnosticCode::DuplicateAlias, s.conflicts[i].rowAlias->range,
                   "inserted row alias conflicts with the target table");
        auto incoming = insertedRow(m, arm);
        arm.incomingTable = m.tables.size();
        conflictVisible.push_back(*arm.incomingTable);
        m.scope.tables.push_back({incoming.alias, *arm.incomingTable});
        m.tables.push_back(std::move(incoming));
        // MySQL also exposes incoming columns to unqualified references.
        conflictShape = shapeForTables(m, conflictVisible);
      }
      bindAssignments(arm.assignments, conflictVisible, conflictShape, false);
      bind(m, arm.where, conflictVisible, false, ctes, outer, pendingQueries, conflictShape);
    }
    Visible returnVisible = visible;
    auto returnShape = visibleShape;
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
        m.kind == StatementKind::Merge && m.targetTable && !m.returning.empty()) {
      returnVisible = {*m.targetTable};
      returnShape = shapeForTables(m, returnVisible);
    }
    if (s.postgresReturning && m.target) bindPostgresReturning(*s.postgresReturning, m, returnVisible);
    if (s.firebirdReturning && m.target) {
      for (const auto version : {DmlRowVersion::Old, DmlRowVersion::New}) {
        auto row = *m.target;
        row.alias = version == DmlRowVersion::Old ? "OLD" : "NEW";
        row.name = {row.alias};
        row.pseudo = true;
        row.rowVersion = version;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({row.alias, m.tables.size()});
        m.tables.push_back(std::move(row));
      }
    }
    const bool sqlServerOutput = c.dialect == Dialect::SQLServer && (!m.returning.empty() || m.outputInto);
    if (sqlServerOutput && m.target && m.targetTable) {
      // T-SQL OUTPUT reads the target through inserted/deleted. Other
      // source relations are accessible only by qualified column references.
      returnVisible.erase(std::remove(returnVisible.begin(),returnVisible.end(),*m.targetTable),returnVisible.end());
      returnShape=std::make_shared<const Shape>();
      for (const auto *label : {"inserted", "deleted"}) {
        if ((m.kind == StatementKind::Insert &&
             std::string(label) == "deleted") ||
            (m.kind == StatementKind::Delete &&
             std::string(label) == "inserted"))
          continue;
        auto pseudo = *m.target;
        pseudo.name = {label};
        pseudo.alias = label;
        pseudo.pseudo = true;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({label, m.tables.size()});
        m.tables.push_back(std::move(pseudo));
      }
    }
    const auto bindOutput=[&](const ModelProjection &p) {
      const auto &expression=m.expressions.at(p.expression);
      if (sqlServerOutput && expression.kind==ExprKind::Star && expression.name.empty())
        c.report(DiagnosticCode::InvalidQueryShape,expression.origin,
                 "OUTPUT star requires a row or table qualifier");
      bind(m, p.expression, returnVisible, false, ctes, outer, pendingQueries,
           returnShape);
    };
    for (auto &p : m.returning) {
      bindOutput(p);
      bindCompositeProjection(m, p);
    }
    if (m.outputInto)
      for (const auto &p:m.outputInto->projections) bindOutput(p);
    for (auto e : m.returningInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, m.context.oraclePlSql);
    for (auto e : m.oracleBulkSelectInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, true);
    // SQL++ LIMIT and OFFSET can read enclosing bindings, but not
    // declarations of the query whose rows they are bounding.
    if (!m.couchbaseBindings.empty()) couchbaseLocalNames.erase(m.id);
    const Frames noPaginationOuter;
    const auto &paginationOuter = c.dialect == Dialect::SQLite || c.dialect == Dialect::Oracle
        ? noPaginationOuter : outer;
    bind(m, m.limit, {}, false, ctes, paginationOuter, pendingQueries,
         std::make_shared<const Shape>());
    bind(m, m.offset, {}, false, ctes, paginationOuter, pendingQueries,
         std::make_shared<const Shape>());
    if (m.rowNumberRange)
      for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
        bind(m, endpoint, {}, false, ctes, paginationOuter, pendingQueries, std::make_shared<const Shape>());
    if (m.mysqlSignal) validateMySqlSignal(c, m);
    for (auto argument : m.arguments)
      bind(m, argument, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>());
    if (m.sqlServerExecute) {
      const auto &execute = *m.sqlServerExecute;
      if (catalog && execute.resultDefinitions)
        for (const auto &result : *execute.resultDefinitions) {
          checkStop(c);
          const auto *ref = std::get_if<SqlServerResultReference>(&result.shape);
          if (!ref || ref->kind != SqlServerResultReference::Kind::TableType) continue;
          const auto type = catalog->findSqlServerType(names, ref->name);
          if (type && !type->sqlServerTableType)
            c.report(DiagnosticCode::InvalidQueryShape, ref->origin, "AS TYPE requires a SQL Server table type");
        }
      for (const auto id : {execute.returnStatus, execute.moduleVariable})
        bind(m, id, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
      if (execute.dynamic) {
        for (const auto fragment : execute.dynamic->command)
          bind(m, fragment, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        bind(m, execute.dynamic->principal, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
      }
      if (execute.spExecuteSql) {
        bindSqlServerDynamicParameters(c, m, catalog);
      } else {
        const auto names = namedActuals(m, m.arguments);
        std::set<std::string_view> supplied;
        bool duplicate = false;
        for (std::size_t i = 0; i < names.size(); ++i) {
          if (!names[i].empty() && !supplied.insert(names[i]).second) {
            duplicate = true;
            c.report(DiagnosticCode::RoutineArgumentName, m.expressions[m.arguments[i]].origin,
                     "EXECUTE parameter is named more than once");
          }
        }
        if (!duplicate && !m.routine.empty() && m.routine.size() <= 3 &&
            std::none_of(m.routine.begin(), m.routine.end(), [](const auto &part) { return part.empty(); }))
          validateRoutine(m.routine, m.arguments.size(), true, s.range, nullptr, names, true, &m);
      }
    } else if (!m.routine.empty() && !bindOracleCollectionProcedure(m)) {
      validateRoutine(m.routine, m.arguments.size(), true, s.range, nullptr, namedActuals(m, m.arguments));
    }
    if (m.ddl) {
      auto &ddl = *m.ddl;
      if (const auto error = mysqlAlterDirectiveError(c.dialect, c.options, ddl.mysqlAlterDirectives))
        c.report(error->code, error->range, error->message);
      else if (c.dialect == Dialect::TiDB)
        if (const auto error = tiDbIndexAlgorithmError(ddl))
          c.report(error->code, error->range, error->message);
      if (ddl.actions.size() == 1 && catalog && catalog->current()) {
        auto &action = ddl.actions.front();
        if (action.ifNotExists && action.index && action.index->name) {
          const auto wanted = asciiUpper(*action.index->name);
          const auto indexes = catalog->listTableIndexes(names, ddl.name, 1024);
          action.indexCreationSkipped = std::any_of(indexes.begin(), indexes.end(), [&](const auto &index) {
            return asciiUpper(index) == wanted;
          });
        }
      }
      if (ddl.transwarpSecondaryIndex && !visible.empty() && m.tables[visible.front()].definition) {
        const auto &index = *ddl.transwarpSecondaryIndex;
        const auto &table = *m.tables[visible.front()].definition;
        if (table.complete && std::none_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
              return asciiUpper(column.name) == asciiUpper(index.column);
            }))
          c.report(DiagnosticCode::UnknownColumn, index.origin, "unknown Transwarp secondary index column: " + index.column);
      }
      const auto ddlShape = m.source && (!ddl.tableIndexes.empty() || ddl.lakehouseLayout || ddl.mppLayout ||
                                       ddl.questDbTable || ddl.monetDbTable)
          ? shapeForTables(m, visible) : visibleShape;
      Visible generationScope = visible;
      auto generationShape = ddlShape;
      const bool pgGeneration = c.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(c.options.extension);
      if (pgGeneration && visible.size() == 1 &&
          std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return action.kind == AlterKind::SetGenerationExpression;
          }) &&
          std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return action.kind == AlterKind::AddColumn || action.kind == AlterKind::DropColumn ||
                   action.kind == AlterKind::DropGenerationExpression;
          })) {
        auto table = m.tables.at(visible.front());
        TableDefinition result;
        if (table.definition) result = *table.definition;
        else {
          result.name = ddl.name.back();
          result.complete = result.arityKnown = false;
        }
        // PostgreSQL binds generation expressions after the column changes.
        if (const auto error = applyTableAlterations(result, ddl, activeProfile(),
              [&](auto first, auto second) { checkStop(c); return columnEquals(first, second); }))
          c.report(error->code, error->range, error->message);
        else {
          chargeColumns(result.columns.size());
          table.definition = std::make_shared<const TableDefinition>(std::move(result));
          table.pseudo = true;
          generationScope = {m.tables.size()};
          m.scope.tables.push_back({table.name.back(), generationScope.front()});
          m.tables.push_back(std::move(table));
          generationShape = shapeForTables(m, generationScope);
        }
      }
      auto bindDdl = [&](ExprId e, bool local, bool generation = false, bool afterAlter = false) {
        const auto localScope = afterAlter ? generationScope : local ? visible : Visible{};
        const auto localShape = afterAlter ? generationShape : local ? ddlShape : std::make_shared<const Shape>();
        bind(m, e, localScope, false, ctes, outer, pendingQueries, localShape,
             1, false, false, false, generation);
      };
      auto constraint = [&](const auto &k) { bindDdl(k.check, true); };
      if (ddl.gbase8sLayout && ddl.gbase8sLayout->fragmentation)
        for (const auto &entry : ddl.gbase8sLayout->fragmentation->entries)
          bindDdl(entry.predicate, true);
      if (ddl.tdengineSubtable) {
        const auto &child = *ddl.tdengineSubtable;
        for (const auto value : child.values) bindDdl(value, false);
        const auto parent = catalog ? catalog->findTable(names, ddl.likeTable) : std::nullopt;
        if (parent && parent->tdengineTagNames) {
          const auto &tags = *parent->tdengineTagNames;
          if (child.columns.empty() && child.values.size() != tags.size())
            c.report(DiagnosticCode::InvalidQueryShape, child.origin, "TDengine subtable tag count differs from the supertable");
          std::set<std::string> distinct;
          for (const auto &name : child.columns) {
            if (!distinct.insert(asciiUpper(name)).second)
              c.report(DiagnosticCode::InvalidQueryShape, child.origin, "duplicate TDengine tag: " + name);
            if (std::none_of(tags.begin(), tags.end(), [&](const auto &tag) { return columnEquals(tag, name); }))
              c.report(DiagnosticCode::UnknownColumn, child.origin, "unknown TDengine supertable tag: " + name);
          }
        }
      }
      if (ddl.flinkLayout && ddl.flinkLayout->watermark)
        bindDdl(ddl.flinkLayout->watermark->expression, true);
      if (ddl.risingWaveWatermark) {
        const auto &watermark = *ddl.risingWaveWatermark;
        bindDdl(watermark.expression, true);
        if (!visible.empty() && m.tables[visible.front()].definition) {
          const auto &definition = *m.tables[visible.front()].definition;
          const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
              [&](const auto &entry) { return columnEquals(entry.name, watermark.column); });
          if (column == definition.columns.end()) {
            if (definition.complete)
              c.report(DiagnosticCode::UnknownColumn, watermark.columnOrigin,
                       "unknown RisingWave watermark column: " + watermark.column);
          } else if (column->sqlType && column->sqlType->family != TypeFamily::Unknown &&
                     (column->sqlType->family != TypeFamily::Timestamp || column->sqlType->arrayDimensions)) {
            c.report(DiagnosticCode::InvalidQueryShape, watermark.columnOrigin,
                     "RisingWave watermarks require a timestamp column");
          }
        }
      }
      if (ddl.questDbTable) {
        const auto &layout = *ddl.questDbTable;
        if (layout.partition && !layout.timestamp)
          c.report(DiagnosticCode::InvalidQueryShape, layout.partitionRange,
                   "QuestDB partitioned tables require a designated timestamp");
        if (layout.timestamp && !visible.empty() && m.tables[visible.front()].definition) {
          const auto &definition = *m.tables[visible.front()].definition;
          const auto &origin = s.ddl->questDbTable->timestamp->range;
          const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
              [&](const auto &entry) { return columnEquals(entry.name, *layout.timestamp); });
          if (column == definition.columns.end()) {
            if (definition.complete)
              c.report(DiagnosticCode::UnknownColumn, origin,
                       "QuestDB designated timestamp column does not exist: " + *layout.timestamp);
          } else if (column->sqlType && column->sqlType->family != TypeFamily::Unknown &&
                     (column->sqlType->family != TypeFamily::Timestamp || column->sqlType->arrayDimensions)) {
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "QuestDB designated timestamp must be TIMESTAMP or TIMESTAMP_NS");
          }
        }
      }
      if (ddl.gbase8cStorage) {
        const auto &storage = *ddl.gbase8cStorage;
        if (storage.fillFactor && (*storage.fillFactor < 10 || *storage.fillFactor > 100))
          c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c FILLFACTOR must be between 10 and 100");
        if (storage.fillFactor && storage.orientation == GBase8cOrientation::Column)
          c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c FILLFACTOR requires row storage");
        if (storage.compressed == true && storage.orientation == GBase8cOrientation::Row)
          c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c COMPRESS requires column storage");
      }
      if (ddl.mppLayout) {
        const auto &layout = *ddl.mppLayout;
        bindDdl(layout.segmentation, true);
        if (layout.targetNodes.size() > 1) {
          std::set<std::string_view> unique;
          for (const auto &node : layout.targetNodes)
            if (!unique.insert(node).second)
              c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate distribution target node");
        }
        if (!visible.empty() && m.tables[visible.front()].definition) {
          const auto &definition = *m.tables[visible.front()].definition;
          const auto comparisonKey = [&](std::string_view name) {
            return caseInsensitiveIdentifiers(c.dialect) || c.options.extension == SqlExtension::GBase8a
                ? asciiUpper(name) : std::string(name);
          };
          std::unordered_map<std::string, const ColumnDefinition *> columns;
          for (const auto &column : definition.columns) columns.emplace(comparisonKey(column.name), &column);
          const auto checkColumns = [&](const auto &names, const auto &syntax, bool partition) {
            std::unordered_set<std::string> seen;
            for (std::size_t i = 0; i < names.size(); ++i) {
              checkStop(c);
              const auto key = comparisonKey(names[i]);
              const auto found = columns.find(key);
              const auto range = syntax[i].range;
              if (!seen.insert(key).second)
                c.report(DiagnosticCode::InvalidQueryShape, range, "duplicate table layout column: " + names[i]);
              if (found == columns.end()) {
                if (definition.complete)
                  c.report(DiagnosticCode::UnknownColumn, range, "unknown table layout column: " + names[i]);
              } else if (c.options.extension == SqlExtension::GBase8a && found->second->sqlType) {
                const auto family = found->second->sqlType->family;
                if (family == TypeFamily::Date || family == TypeFamily::Time || family == TypeFamily::Timestamp)
                  c.report(DiagnosticCode::InvalidQueryShape, range,
                           "GBase 8a distribution keys do not support temporal columns");
              } else if (!partition && c.options.extension == SqlExtension::GBase8c &&
                         layout.placement == MppPlacement::Modulo && found->second->sqlType) {
                const auto &type = *found->second->sqlType;
                if (type.arrayDimensions || type.family == TypeFamily::Decimal || type.family == TypeFamily::Numeric ||
                    type.family == TypeFamily::Floating || type.family == TypeFamily::Character ||
                    type.family == TypeFamily::VarCharacter || type.family == TypeFamily::String ||
                    type.family == TypeFamily::Bytes || type.family == TypeFamily::Timestamp || type.family == TypeFamily::Time)
                  c.report(DiagnosticCode::InvalidQueryShape, range,
                           "GBase 8c MODULO does not support this distribution key type");
              } else if (partition && c.dialect == Dialect::Exasol && found->second->sqlType) {
                const auto &type = *found->second->sqlType;
                if (type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter ||
                    type.family == TypeFamily::String || type.family == TypeFamily::Time || type.arrayDimensions)
                  c.report(DiagnosticCode::InvalidQueryShape, range,
                           "Exasol partition columns require fixed-size sortable types");
              }
            }
          };
          const auto &layoutSyntax = *s.ddl->mppLayout;
          checkColumns(layout.distributionColumns, layoutSyntax.distributionColumns, false);
          checkColumns(layout.partitionColumns, layoutSyntax.partitionColumns, true);
          checkColumns(layout.sortColumns, layoutSyntax.sortColumns, false);
        }
      }
      if (ddl.phoenixLayout)
        for (auto split : ddl.phoenixLayout->splitPoints)
          bind(m, split, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (ddl.lakehouseLayout) {
        const auto &layout = *ddl.lakehouseLayout;
        for (const auto key : layout.clustering) bindDdl(key, true);
        for (const auto key : layout.partitionExpressions) bindDdl(key, true);
        if (m.kind == StatementKind::Create && ddl.object == ObjectKind::Table &&
            !visible.empty() && m.tables[visible.front()].definition) {
          const auto &definition = *m.tables[visible.front()].definition;
          std::unordered_map<std::string_view, const ColumnDefinition *> columns;
          for (const auto &column : definition.columns) columns.emplace(column.name, &column);
          const auto findColumn = [&](std::string_view name, SourceRange range) -> const ColumnDefinition * {
            const auto found = columns.find(name);
            if (found != columns.end()) return found->second;
            if (definition.complete)
              c.report(DiagnosticCode::UnknownColumn, range, "unknown table layout column: " + std::string(name));
            return nullptr;
          };
          std::set<std::tuple<std::string_view, LakehouseTransform, std::optional<std::uint32_t>>> partitionKeys;
          for (const auto &key : layout.partitions) {
            checkStop(c);
            if (!partitionKeys.emplace(key.column, key.transform, key.size).second)
              c.report(DiagnosticCode::InvalidQueryShape, key.origin, "duplicate table partition key");
            const auto *column = findColumn(key.column, key.origin);
            if (c.dialect != Dialect::Dremio || !column || !column->sqlType) continue;
            const auto &type = *column->sqlType;
            const bool temporal = key.transform == LakehouseTransform::Year || key.transform == LakehouseTransform::Month ||
                                  key.transform == LakehouseTransform::Day || key.transform == LakehouseTransform::Hour;
            if (type.structured || type.arrayDimensions || type.flavor == "dremio-variant" ||
                (temporal && type.family != TypeFamily::Unknown && type.family != TypeFamily::Timestamp &&
                 (key.transform == LakehouseTransform::Hour || type.family != TypeFamily::Date)))
              c.report(DiagnosticCode::InvalidQueryShape, key.origin, "column type is incompatible with the Dremio partition transform");
          }
          std::set<std::string_view> sortKeys;
          for (const auto &key : layout.localSort) {
            checkStop(c);
            findColumn(key, layout.origin);
            if (!sortKeys.insert(key).second)
              c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate table local sort key");
          }
          if (c.dialect == Dialect::Impala && m.source) {
            const auto source = output(c.model.queries.at(m.source - 1));
            if (!ddl.definitions.empty())
              c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Impala CREATE TABLE AS SELECT must infer column types");
            if (source.complete && layout.partitions.size() <= source.columns.size()) {
              const auto suffix = source.columns.end() - layout.partitions.size();
              if (!std::equal(layout.partitions.begin(), layout.partitions.end(), suffix,
                      [](const auto &key, const auto &column) { return key.column == column.name; }))
                c.report(DiagnosticCode::InvalidQueryShape, layout.origin,
                         "Impala CREATE TABLE AS SELECT must end its projection with the partition columns in order");
            }
          }
        }
      }
      auto column = [&](const auto &col) {
        bindDdl(col.defaultValue, false);
        bindDdl(col.generated, true, pgGeneration);
        bindDdl(col.identityStart, false);
        bindDdl(col.identityIncrement, false);
        for (const auto &k : col.constraints)
          constraint(k);
      };
      for (const auto &col : ddl.definitions)
        column(col);
      for (const auto &k : ddl.constraints)
        constraint(k);
      for (const auto &action : ddl.actions) {
        const bool altersGeneration = action.kind == AlterKind::SetGenerationExpression;
        bindDdl(action.value, action.kind == AlterKind::AlterType, altersGeneration, altersGeneration);
        if (action.column)
          column(*action.column);
        if (action.constraint)
          constraint(*action.constraint);
      }
      const auto bindPartitionValues = [&](const auto &definitions) {
        for (const auto &definition : definitions)
          for (const auto &tuple : definition.values)
            for (const auto &value : tuple) bindDdl(value.expression, false);
      };
      const auto bindIndexPartition = [&](const auto &index, const auto &bindKey) {
        if (!index || !index->partition) return;
        const auto &layout = *index->partition;
        bindKey(layout.keyExpression);
        if (layout.subpartition) bindKey(layout.subpartition->keyExpression);
        bindPartitionValues(layout.definitions);
      };
      if (std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return action.index && !action.index->ydb;
          })) {
        Visible indexScope = visible;
        auto indexShape = ddlShape;
        if (visible.size() == 1 && c.dialect != Dialect::TiDB &&
            std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
              return !mysqlIndexAlteration(action.kind);
            })) {
          // TiDB checks index columns against the input table. The other
          // MySQL-family frontends bind them against the final change.
          auto table = m.tables.at(visible.front());
          TableDefinition result;
          if (table.definition) result = *table.definition;
          else {
            result.name = ddl.name.back();
            result.complete = result.arityKnown = false;
          }
          if (const auto error = applyTableAlterations(result, ddl, activeProfile(),
                [&](auto first, auto second) { checkStop(c); return columnEquals(first, second); }))
            c.report(error->code, error->range, error->message);
          else {
            chargeColumns(result.columns.size());
            table.definition = std::make_shared<const TableDefinition>(std::move(result));
            table.pseudo = true;
            indexScope = {m.tables.size()};
            m.scope.tables.push_back({table.name.back(), indexScope.front()});
            m.tables.push_back(std::move(table));
            indexShape = shapeForTables(m, indexScope);
          }
        }
        for (const auto &action : ddl.actions)
          if (action.index && !action.indexCreationSkipped) {
            bindIndexPartition(action.index->polarDbX, [&](ExprId expression) {
              bind(m, expression, indexScope, false, ctes, outer, pendingQueries, indexShape);
            });
            bind(m, action.index->predicate, indexScope, false, ctes, outer, pendingQueries, indexShape);
            for (const auto &key : action.index->keys) {
              bind(m, key.expression, indexScope, false, ctes, outer, pendingQueries, indexShape);
              bindDdl(key.prefixLength, false);
            }
          }
      }
      for (const auto &key : ddl.keys) {
        bindDdl(key.expression, true);
        bindDdl(key.prefixLength, false);
      }
      if (ddl.sapIqIndex) validateSapIqIndex(c, m);
      if (ddl.couchbaseIndex) {
        const auto &index = *ddl.couchbaseIndex;
        bindDdl(index.options, false);
        for (const auto key : index.hashPartitionKeys) bindDdl(key, true);
        for (const auto &entry : index.build)
          if (const auto *value = std::get_if<ExprId>(&entry.value)) bindDdl(*value, false);
      }
      if (ddl.oracleDomainIndex) {
        for (const auto column : ddl.oracleDomainIndex->filterColumns) bindDdl(column, true);
        for (const auto &order : ddl.oracleDomainIndex->orderColumns) bindDdl(order.column, true);
      }
      const auto bindIndexKey = [&](ExprId expression) { bindDdl(expression, true); };
      bindIndexPartition(ddl.polarDbXIndex, bindIndexKey);
      for (const auto &index:ddl.tableIndexes) {
        bindIndexPartition(index.polarDbX, bindIndexKey);
        bindDdl(index.predicate, true);
        for (const auto &key:index.keys) {
          bindDdl(key.expression,true);
          bindDdl(key.prefixLength,false);
        }
      }
      if (ddl.partition) {
        if (s.kind != StatementKind::Alter || ddl.actions.empty()) {
          bindDdl(ddl.partition->keyExpression, true);
          if (ddl.partition->subpartition) bindDdl(ddl.partition->subpartition->keyExpression, true);
        }
        bindPartitionValues(ddl.partition->definitions);
      }
      if (ddl.partitionOperation) bindPartitionValues(ddl.partitionOperation->definitions);
      if (ddl.oraclePartition) {
        visitOraclePartitionExpressions(*ddl.oraclePartition, [&](ExprId expression) { bindDdl(expression, false); });
        validateOraclePartition(c, m);
      }
      if (ddl.oraclePartitionOperation) {
        visitOraclePartitionOperationExpressions(*ddl.oraclePartitionOperation, [&](ExprId expression) {
          bindDdl(expression, false);
        });
        validateOraclePartitionOperation(c, m, catalog);
      }
      if (ddl.postgresPartition) {
        for (const auto &key : ddl.postgresPartition->keys) bindDdl(key.expression, true);
        validatePgPartition(c, m);
      }
      if (ddl.postgresPartitionLink) {
        if (const auto &bounds = ddl.postgresPartitionLink->bounds) {
          for (const auto &datum : bounds->lower) bindDdl(datum.expression, false);
          for (const auto &datum : bounds->upper) bindDdl(datum.expression, false);
        }
        validatePgPartitionLink(c, m, catalog);
      }
      for (const auto &point : ddl.yugabyteSplitPoints)
        for (const auto &bound : point.bounds) bindDdl(bound.expression, false);
      if (ddl.sqlServerAlterIndex) bindDdl(ddl.sqlServerAlterIndex->partition, false);
      bindDdl(ddl.predicate, true);
      if (c.options.extension == SqlExtension::SpannerPostgres || c.options.extension == SqlExtension::Spanner)
        validateSpannerDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
      if (c.options.extension == SqlExtension::Hologres)
        validateHologresDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr);
      if (ddl.cqlIndex && m.kind == StatementKind::Create)
        validateCqlIndex(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
      if (isGreenplumFamily(c.options.extension)) validateGreenplumTable(c, m);
      if (ddl.fireboltTable)
        validateFireboltTable(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
      if (ddl.fabricWarehouseTable && !m.source) validateFabricWarehouseTable(c, m, nullptr);
      if (ddl.synapseTable) {
        if (ddl.synapseTable->partition)
          for (const auto bound : ddl.synapseTable->partition->boundaries) bindDdl(bound, false);
        const auto source = m.source ? std::optional{output(c.model.queries[m.source - 1])} : std::nullopt;
        validateSynapseLayout(c, m, source ? &*source : nullptr);
      }
      if (c.options.extension == SqlExtension::CrateDb) {
        if (ddl.crateTable)
          for (const auto &setting : ddl.crateTable->settings) bindDdl(setting.expression, false);
        validateCrateTable(c, m);
      }
      if (c.dialect == Dialect::Ydb) {
        if (ddl.ydbTable)
          for (const auto &setting : ddl.ydbTable->settings) bindDdl(setting.expression, false);
        validateYdbTable(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr);
      }
      if (ddl.monetDbTable) bindDdl(ddl.monetDbTable->key, true);
      if (ddl.monetDbLink) {
        const auto &link = *ddl.monetDbLink;
        bindDdl(link.lower, false);
        bindDdl(link.upper, false);
        for (auto value : link.values) bindDdl(value, false);
      }
      if (c.dialect == Dialect::MonetDb)
        validateMonetDbDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
      bindDdl(ddl.commentValue, false);
      if (ddl.duckDbMacro)
        for (const auto &parameter : ddl.duckDbMacro->parameters) {
          bindDdl(parameter.defaultValue, false);
          std::vector<ExprId> work{parameter.defaultValue};
          std::unordered_set<ExprId> visited;
          while (!work.empty()) {
            checkStop(c);
            const auto id = work.back();
            work.pop_back();
            if (!id || !visited.insert(id).second) continue;
            const auto &expression = m.expressions.at(id);
            const bool volatileCall = expression.kind == ExprKind::Call &&
                (callVolatility(expression, c.dialect) == FunctionVolatility::Volatile ||
                 (expression.name.size() == 1 &&
                  (asciiUpper(expression.name.front()) == "UUID" ||
                   asciiUpper(expression.name.front()) == "GEN_RANDOM_UUID")));
            if (expression.kind == ExprKind::Name || volatileCall ||
                expression.kind == ExprKind::Parameter || expression.query ||
                expression.kind == ExprKind::Window || expression.window ||
                builtinAggregate(expression, c.dialect)) {
              c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                       "DuckDB macro defaults require constant expressions");
              break;
            }
            work.insert(work.end(), expression.operands.begin(), expression.operands.end());
          }
        }
      for (const auto &opt : ddl.sequenceOptions)
        bindDdl(opt.second, false);
      validatePostgresConstraints(c, m, catalog);
      if (c.dialect == Dialect::SQLServer) validateSqlServerLocalIndexes(c, m);
      if (c.dialect == Dialect::MariaDB && ddl.object == ObjectKind::Table) {
        std::unordered_set<std::string> primaryColumns;
        for (const auto &key : ddl.constraints)
          if (key.kind == ConstraintKind::PrimaryKey)
            for (const auto &name : key.columns) primaryColumns.insert(asciiUpper(name));
        const auto verify = [&](const auto &column) {
          if (!column.visibility || column.visibility->visible || column.generated ||
              column.identity != IdentityKind::None ||
              (column.type.name.size() == 1 && asciiUpper(column.type.name.front()) == "SERIAL")) return;
          const bool notNull = column.nullable == false ||
              primaryColumns.count(asciiUpper(column.name)) ||
              std::any_of(column.constraints.begin(), column.constraints.end(),
                          [](const auto &key) { return key.kind == ConstraintKind::PrimaryKey; });
          if (notNull && (!column.defaultValue || m.expressions.at(column.defaultValue).kind == ExprKind::Null))
            c.report(DiagnosticCode::InvalidQueryShape, column.visibility->origin,
                     "a non-null MariaDB invisible column requires a non-NULL default or automatic value");
        };
        for (const auto &column : ddl.definitions) verify(column);
        for (const auto &action : ddl.actions)
          if (action.column) verify(*action.column);
      }
      const bool tableType = c.dialect == Dialect::SQLServer && ddl.object == ObjectKind::Type;
      if ((s.kind == StatementKind::Create || s.kind == StatementKind::DeclareTableVariable) &&
          (ddl.object == ObjectKind::Table || tableType) && !ddl.definitions.empty()) {
        if (std::all_of(ddl.definitions.begin(), ddl.definitions.end(), [](const auto &column) {
              return column.visibility && !column.visibility->visible;
            }))
          c.report(DiagnosticCode::InvalidQueryShape, s.range, "a table must have a visible column");
        using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
        std::unordered_map<std::string, const Column *> columnsSeen;
        std::unordered_set<std::string> constraintsSeen;
        const auto keyName = [&](const std::string &name) {
          return tableType && names.sqlServerScalarCaseSensitive == false ? asciiUpper(name) : name;
        };
        std::size_t primaryKeys = 0;
        for (const auto &col : ddl.definitions)
          if (!columnsSeen.emplace(keyName(col.name), &col).second)
            c.report(DiagnosticCode::DuplicateAlias, col.origin,
                     "duplicate declared column: " + col.name);
        auto validateConstraint = [&](const auto &key) {
          if (key.name && !constraintsSeen.emplace(keyName(*key.name)).second)
            c.report(DiagnosticCode::DuplicateAlias, key.origin,
                     "duplicate constraint name");
          if (key.kind == ConstraintKind::PrimaryKey && ++primaryKeys > 1)
            c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                     "multiple primary keys");
          for (const auto &column : key.columns) {
            const auto entry = columnsSeen.find(keyName(column));
            if (entry == columnsSeen.end()) {
              if (!tableType || names.sqlServerScalarCaseSensitive.has_value() ||
                  std::none_of(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &field) {
                    return asciiUpper(field.name) == asciiUpper(column);
                  }))
                c.report(DiagnosticCode::UnknownColumn, key.origin,
                         "constraint column is not declared: " + column);
            } else if (tableType && key.kind == ConstraintKind::PrimaryKey && entry->second->nullable == true) {
              c.report(DiagnosticCode::InvalidQueryShape, entry->second->nullabilityOrigin,
                       "a SQL Server table type primary key column cannot be nullable");
            }
          }
        };
        for (const auto &col : ddl.definitions)
          for (const auto &key : col.constraints)
            validateConstraint(key);
        for (const auto &key : ddl.constraints)
          validateConstraint(key);
      }
      if (m.source && !ddl.columns.empty() &&
          !(ddl.object == ObjectKind::Table && usesPartialCtasNames(c.options.extension))) {
        const auto definition = output(c.model.queries[m.source - 1]);
        if (definition.arityKnown &&
            definition.columns.size() != ddl.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, s.range,
                   "DDL column/source query counts differ");
      }
    }
    if (m.transaction && m.transaction->cockroachTimestamp) {
      auto &timestamp = m.transaction->cockroachTimestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (const auto error = validateCockroachTimestampSyntax(c, m, timestamp, true))
        c.report(error->code, error->range, error->message);
    }
    if (m.transaction && m.transaction->tiDbSnapshot) {
      auto &timestamp = m.transaction->tiDbSnapshot->timestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      validateTiDbTimestamp(c, m, timestamp);
    }
    if (c.dialect == Dialect::Derby || (c.dialect == Dialect::PostgreSQL &&
        (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)))
      validateGeneratedColumnWrites(c, m, insertSourceWidth);
    if (c.options.extension == SqlExtension::Dameng)
      validateDamengIdentityWrites(m, s);
    auto id = m.id;
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None)
      validateOracleSequenceUse(m, loweringDepth == 1 || oracleSequenceProjection);
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None)
      validateOracleViewWrite(c, m);
    inferModelTypes(m, {c.dialect, c.options.extension});
    if (m.derbyCursor && m.derbyCursor->mode == DerbyCursorMode::Update) validateDerbyUpdatableCursor(s, m);
    if (!m.rowLocks.empty() && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresRowLocks)) {
      const auto features = inspectQueryFeatures(m, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      const auto restriction = m.distinct ? "DISTINCT" :
          (!m.groupBy.empty() || !m.groupingSets.empty() || m.having) ? "GROUP BY or HAVING" :
          features && features->aggregate ? "aggregate functions" :
          features && features->window ? "window functions" :
          features && features->tableFunction ? "set-returning projections" : nullptr;
      if (restriction)
        c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
                 std::string("row locking cannot be applied in a query with ") + restriction);
    }
    if (m.ddl && m.ddl->object == ObjectKind::Index && c.dialect == Dialect::Oracle)
      validateOracleIndex(c, m);
    if (c.options.extension == SqlExtension::DuckDb)
      prepareDuckDbColumns(m);
    if (m.valuesQuery) finishValuesOutput(m);
    if (m.mysqlSelectInto && (!m.setOperation || m.tables.front().definition->arityKnown)) {
      const auto shape = output(m);
      if (shape.arityKnown && shape.columns.size() != m.mysqlSelectInto->targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.mysqlSelectInto->origin,
                 "SELECT INTO variable count does not match the output columns");
    }
    if (std::any_of(m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return p.duckDbExpanded || !p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty() ||
              (c.dialect == Dialect::QuestDb && !p.alias.empty()) ||
              (c.options.extension == SqlExtension::DuckDb && m.expressions.at(p.expression).kind == ExprKind::Star);
        }))
      (void)output(m, true);
    if (c.dialect == Dialect::Exasol) bindExasolLocalAliases(c, m);
    validateMariaDbSequenceOptions(c, m);
    if (m.ddl && m.ddl->couchbaseNamespace) validateCouchbaseNamespace(c, m);
    if (m.ddl && m.ddl->couchbaseIndex) validateCouchbaseIndex(c, m);
    if (m.vitessSequence)
      validateVitessSequence(c, m, loweringDepth > 1 && !commandBody);
    c.model.queries[id - 1] = std::move(m);
    bindingOrder.push_back(id);
    return id;
  }

  std::shared_ptr<const TableDefinition> queryOutput(QueryId id) {
    const auto &statement = c.model.queries.at(id - 1);
    if (statement.ddl && statement.ddl->auroraDsqlAsync) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"job_id", ValueType::String});
      return definition;
    }
    if (statement.sqlServerAssignsFromSelect() || statement.mysqlSelectInto || statement.mysqlFileOutput)
      return {};
    if (statement.postgresSearchPath && statement.postgresSearchPath->action == PgSearchPathAction::Show) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"search_path", ValueType::String});
      return definition;
    }
    if (statement.postgresWalWait) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"status", ValueType::String});
      return definition;
    }
    if (statement.postgresRuntimeSetting && statement.postgresRuntimeSetting->action == PgSettingAction::Show) {
      const auto &setting = *statement.postgresRuntimeSetting;
      auto definition = std::make_shared<TableDefinition>();
      if (setting.form == PgSettingForm::All) {
        definition->columns = {{"name", ValueType::String}, {"setting", ValueType::String}, {"description", ValueType::String}};
      } else {
        std::string columnName;
        for (const auto &part : setting.parameter) {
          if (!columnName.empty()) columnName += '.';
          columnName += part;
        }
        const auto upper = asciiUpper(columnName);
        if (upper == "TIMEZONE") columnName = "TimeZone";
        if (upper == "DATESTYLE") columnName = "DateStyle";
        if (upper == "INTERVALSTYLE") columnName = "IntervalStyle";
        definition->columns.push_back({std::move(columnName), ValueType::String});
      }
      return definition;
    }
    if (statement.mysqlHandler && statement.mysqlHandler->action == MySqlHandlerAction::Read)
      return statement.tables.empty() ? nullptr : statement.tables.front().definition;
    if (!statement.h2Explain && !statement.postgresExplain && !statement.cockroachExplain &&
        (statement.kind == StatementKind::Select ? bool(statement.target) : statement.returning.empty()))
      return {};
    return std::make_shared<const TableDefinition>(output(statement));
  }
  std::shared_ptr<const SqlServerBatchAnalysis> sqlServerBatchResults() {
    auto batch = std::make_shared<SqlServerBatchAnalysis>();
    batch->resultCountKnown = true;
    for (const auto root : c.model.roots) {
      checkStop(c);
      const auto &query = c.model.at(root - 1);
      const auto noResult = [&] {
        if (query.sqlServerSet) {
          const auto &options = query.sqlServerSet->options;
          return std::none_of(options.begin(), options.end(), [](const auto option) {
            return option == SqlServerSetOption::FmtOnly || option == SqlServerSetOption::StatisticsXml ||
                   option == SqlServerSetOption::StatisticsProfile || option == SqlServerSetOption::BabelfishShowplanAll ||
                   option == SqlServerSetOption::BabelfishStatisticsProfile;
          });
        }
        return query.sqlServerAssignsFromSelect() || query.kind == StatementKind::SqlServerDeclareScalar ||
               query.kind == StatementKind::SqlServerAssignScalar || query.kind == StatementKind::DeclareTableVariable ||
               (query.target && query.target->sqlServerTableVariable && query.returning.empty() &&
                (query.kind == StatementKind::Insert || query.kind == StatementKind::Update ||
                 query.kind == StatementKind::Delete || query.kind == StatementKind::Merge));
      };
      if (noResult()) continue;
      if ((query.kind != StatementKind::Select && query.returning.empty()) ||
          (query.kind == StatementKind::Select && query.target)) {
        batch->resultCountKnown = false;
        break;
      }
      if (auto columns = queryOutput(root)) batch->resultSets.push_back(std::move(columns));
    }
    return batch;
  }
  std::shared_ptr<const std::vector<MySqlExpressionWrite>> takeMySqlExpressionWrites() {
    if (mysqlExpressionWrites.empty()) return {};
    mysqlWrittenNames.clear();
    return std::make_shared<const std::vector<MySqlExpressionWrite>>(std::exchange(mysqlExpressionWrites, {}));
  }

  void resolveTrinoProjection(ModelSelect &query, ModelProjection &projection, const Visible &visible) {
    auto &expression = query.expressions.at(projection.expression);
    if (expression.kind != ExprKind::TrinoRelationOrRowWildcard) return;
    const auto &operand = query.expressions.at(expression.operands.front());
    const auto parts = operand.name.size();
    std::vector<std::size_t> relations;
    if (parts <= 3) {
      for (const auto index : visible) {
        checkStop(c);
        if (matchesTable(query, index, operand.name)) relations.push_back(index);
      }
    }
    if (relations.empty() && parts != 1) {
      expression.kind = ExprKind::TrinoRowWildcard;
      return;
    }
    if (relations.empty()) {
      c.report(DiagnosticCode::UnknownTable, operand.origin,
               "Trino wildcard requires a visible relation or a qualified ROW field");
    } else if (parts >= 2) {
      const std::vector<std::string> prefix{operand.name.front()};
      for (const auto index : visible) {
        checkStop(c);
        const auto &table = query.tables.at(index).definition;
        if (!table || !matchesTable(query, index, prefix)) continue;
        const auto hasRow = std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &field) {
          const auto &type = field.sqlType;
          return type && type->structured && type->structured->kind == StructuredTypeKind::Row &&
                 !type->arrayDimensions && columnEquals(field.name, operand.name[1]);
        });
        if (hasRow) {
          c.report(DiagnosticCode::AmbiguousColumn, operand.origin,
                   "Trino wildcard matches both a relation name and a ROW field");
          break;
        }
      }
    }
    if (!projection.trinoWildcardAliases.empty())
      projection.trinoWildcardRelations = std::move(relations);
    expression.kind = ExprKind::Star;
    expression.name = operand.name;
    expression.name.push_back("*");
    expression.nameQuoted = operand.nameQuoted;
    expression.nameQuoted.push_back(false);
    expression.operands.clear();
  }

  void bindCompositeProjection(ModelSelect &query, ModelProjection &projection) {
    auto &whole = query.expressions.at(projection.expression);
    const bool trino = whole.kind == ExprKind::TrinoRowWildcard;
    const bool relationAliases = whole.kind == ExprKind::Star && !projection.trinoWildcardAliases.empty();
    if (!trino && !relationAliases && whole.kind != ExprKind::PostgresCompositeWildcard) return;
    whole.expandsComposite = true;
    query.hasCompositeExpansion = true;
    auto fields = std::make_shared<TableDefinition>();
    const auto &aliases = projection.trinoWildcardAliases;
    if (relationAliases) {
      const auto &relations = projection.trinoWildcardRelations;
      const auto known = !relations.empty() && std::all_of(relations.begin(), relations.end(), [&](auto index) {
        const auto &definition = query.tables.at(index).definition;
        return definition && definition->arityKnown;
      });
      if (known) {
        for (const auto table : relations) {
          const auto &definition = *query.tables.at(table).definition;
          for (std::size_t i = 0; i < definition.columns.size(); ++i) {
            checkStop(c);
            const auto &field = definition.columns[i];
            if (field.hidden) continue;
            if (fields->columns.size() >= c.options.limits.columnsPerQuery)
              limit("Trino relation expansion exceeds the column limit");
            fields->columns.push_back(field);
            projection.trinoWildcardColumns.push_back({table, i, query.id});
          }
        }
        chargeColumns(fields->columns.size());
        if (aliases.size() != fields->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, whole.origin,
                   "Trino wildcard output alias count must match the relation column count");
        for (std::size_t i = 0; i < std::min(aliases.size(), fields->columns.size()); ++i)
          fields->columns[i].name = aliases[i];
      } else {
        chargeColumns(aliases.size());
        for (const auto &name : aliases) fields->columns.push_back({name});
      }
      projection.compositeFields = std::move(fields);
      return;
    }
    const auto &input = query.expressions.at(whole.operands.front());
    if (trino) {
      const auto type = earlyRowSourceType(query, whole.operands.front());
      if (type.structured && type.structured->kind == StructuredTypeKind::Row && !type.arrayDimensions) {
        const auto &shape = *type.structured;
        if (!aliases.empty() && aliases.size() != shape.fields.size())
          c.report(DiagnosticCode::InvalidQueryShape, whole.origin,
                   "Trino row wildcard output alias count must match the ROW field count");
        if (shape.fields.size() > c.options.limits.columnsPerQuery) limit("Trino row expansion exceeds the column limit");
        chargeColumns(shape.fields.size());
        for (std::size_t i = 0; i < shape.fields.size(); ++i) {
          const auto &field = shape.fields[i];
          const auto name = i < aliases.size() ? aliases[i] :
              i < shape.names.size() ? shape.names[i] : std::string{};
          fields->columns.push_back({name, valueCategory(field), std::make_shared<const SqlType>(field)});
        }
      } else if (type.family != TypeFamily::Unknown || type.arrayDimensions || type.structured || !type.opaqueName.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, whole.origin, "Trino expression wildcard requires a ROW value");
        fields->complete = fields->arityKnown = false;
      } else if (!aliases.empty()) {
        chargeColumns(aliases.size());
        for (const auto &name : aliases) fields->columns.push_back({name});
      } else {
        fields->complete = fields->arityKnown = false;
      }
    } else if (input.kind == ExprKind::Row) {
      if (input.operands.size() > c.options.limits.columnsPerQuery)
        limit("composite output column limit exceeded");
      chargeColumns(input.operands.size());
      for (std::size_t i = 0; i < input.operands.size(); ++i)
        fields->columns.push_back({"f" + std::to_string(i + 1), query.expressions.at(input.operands[i]).type});
    } else if (const auto *record = postgresCompositeDefinition(c.model, input, c.options, &query)) {
      chargeColumns(record->columns.size());
      fields->complete = record->complete;
      fields->arityKnown = record->arityKnown;
      for (const auto &column : record->columns)
        if (!column.hidden) fields->columns.push_back(column);
    } else {
      fields->complete = fields->arityKnown = false;
    }
    projection.compositeFields = std::move(fields);
  }

  std::optional<std::size_t> selectArity(QueryId id) {
    const auto &statement = c.model.queries.at(id - 1);
    if (statement.kind != StatementKind::Select || statement.sqlServerAssignsFromSelect())
      return {};
    if (statement.setOperation && !statement.tables.empty() &&
        statement.tables.front().definition && !statement.tables.front().definition->arityKnown)
      return {};
    const auto definition = output(statement);
    if (definition.arityKnown)
      return definition.columns.size();
    return {};
  }

private:
  void validateSqlServerXmlModify(const SqlType *type, ValueType category, SourceRange origin) {
    if (!names.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
      c.report(DiagnosticCode::InvalidQueryShape, origin, "XML modify requires SET QUOTED_IDENTIFIER ON");
    if ((type && (type->family != TypeFamily::Unknown || !type->opaqueName.empty()) &&
         sqlServerMethodOwner(type->opaqueName) != SqlServerMethodOwner::Xml) ||
        (!type && category != ValueType::Unknown && category != ValueType::Null))
      c.report(DiagnosticCode::InvalidQueryShape, origin, "XML modify requires an XML variable or column");
  }
  std::shared_ptr<const ModelSqlServerScalarAssignment> lowerSqlServerAssignment(const SqlServerScalarAssignment &syntax) {
    const auto &variable = syntax.variable;
    const auto local = std::find_if(c.names.localSymbols().begin(), c.names.localSymbols().end(), [&](const auto &symbol) {
      if (symbol.name.size() != 1) return false;
      return names.sqlServerScalarCaseSensitive == true ? symbol.name.front() == variable.name
          : asciiUpper(symbol.name.front()) == asciiUpper(variable.name);
    });
    const auto scalar = local == c.names.localSymbols().end() ? resolveSqlServerScalar(variable.name, variable.origin) : std::nullopt;
    if (syntax.operation == SqlServerScalarOperator::XmlModify) {
      if (local != c.names.localSymbols().end()) validateSqlServerXmlModify(local->sqlType.get(), local->type, variable.origin);
      else validateSqlServerXmlModify(scalar ? names.sqlServerScalars->at(*scalar).type.get() : nullptr,
                                      ValueType::Unknown, variable.origin);
    }
    return std::make_shared<const ModelSqlServerScalarAssignment>(
        ModelSqlServerScalarAssignment{syntax, local == c.names.localSymbols().end() ? 0u : local->symbol});
  }
  std::string scalarNameKey(std::string_view name) const {
    return names.sqlServerScalarCaseSensitive == false ? asciiUpper(name) : std::string(name);
  }
  std::optional<std::size_t> resolveSqlServerScalar(std::string_view name, SourceRange origin,
                                                    bool requireKnown = false) {
    if (scalarDeclarationNames.count(scalarNameKey(name))) {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "SQL Server variables cannot be referenced in their own DECLARE statement: " + std::string(name));
      return {};
    }
    const auto scalar = sqlServerScalarIndex(names, name);
    if (scalar || (!requireKnown && !names.sqlServerScalarsComplete)) return scalar;
    // The server's identifier collation may permit a differently cased name.
    if (!names.sqlServerScalarCaseSensitive.has_value() && names.sqlServerScalars) {
      auto folded = names;
      folded.sqlServerScalarCaseSensitive = false;
      if (sqlServerScalarIndex(folded, name)) return {};
    }
    c.report(DiagnosticCode::InvalidQueryShape, origin, "undeclared SQL Server scalar variable: " + std::string(name));
    return {};
  }
  void validateOracleSequenceUse(const ModelStatement &query, bool allowProjection) {
    if (std::none_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
          return expression.kind == ExprKind::OracleSequenceValue;
        })) return;
    std::vector<bool> allowed(query.expressions.size());
    std::vector<ExprId> roots;
    const auto assignments = [&](const auto &items) {
      for (const auto &assignment : items) roots.push_back(assignment.value);
    };
    const bool selectProjection = query.kind == StatementKind::Select && allowProjection && !query.distinct &&
        !query.setOperation && !query.groupByAll && query.groupBy.empty() && query.groupingSets.empty() &&
        !query.having && query.orderBy.empty() && query.limitSyntax == LimitSyntax::None;
    if (selectProjection) {
      const auto features = inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      checkStop(c);
      if (features && !features->aggregate)
        for (const auto &projection : query.projections) roots.push_back(projection.expression);
    }
    if (query.kind == StatementKind::Insert)
      for (const auto &row : query.rows) roots.insert(roots.end(), row.begin(), row.end());
    if (query.oracleMultiInsert)
      for (const auto &branch : query.oracleMultiInsert->branches)
        for (const auto &target : branch.targets)
          roots.insert(roots.end(), target.values.begin(), target.values.end());
    if (query.kind == StatementKind::Update) assignments(query.assignments);
    for (const auto &clause : query.mergeClauses) {
      assignments(clause.assignments);
      roots.insert(roots.end(), clause.values.begin(), clause.values.end());
    }
    if (query.ddl && query.ddl->object == ObjectKind::Table) {
      for (const auto &column : query.ddl->definitions) roots.push_back(column.defaultValue);
      for (const auto &action : query.ddl->actions) {
        if (action.column) roots.push_back(action.column->defaultValue);
        if (action.kind == AlterKind::SetDefault) roots.push_back(action.value);
      }
    }
    while (!roots.empty()) {
      checkStop(c);
      const auto id = roots.back();
      roots.pop_back();
      if (!id || allowed[id]) continue;
      const auto &expression = query.expressions.at(id);
      allowed[id] = true;
      if (expression.kind != ExprKind::Window && callKind(expression, c.dialect) != RoutineKind::Aggregate)
        roots.insert(roots.end(), expression.operands.begin(), expression.operands.end());
    }
    for (std::size_t id = 1; id < query.expressions.size(); ++id) {
      const auto &expression = query.expressions[id];
      if (expression.kind == ExprKind::OracleSequenceValue && !allowed[id])
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Oracle sequence " + expression.value + " is not permitted in this clause or query block");
    }
  }

  void lowerPackage(ModelStatement &statement,const PackageSyntax &syntax,
                    const std::unordered_map<ExprId,ExprId> &ids) {
    using Kind=PackageDeclarationKind;
    auto package=std::make_shared<ModelPackage>();
    package->name=qualified(c,syntax.name);
    package->edition=syntax.edition;
    package->auth=syntax.auth;
    package->drop=syntax.drop;
    package->replace=syntax.replace;
    package->bodyOnly=syntax.bodyOnly;
    const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
    statement.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    for (const auto &pragma : syntax.edbRestrictions)
      package->edbRestrictions.push_back({identifier(c, pragma.routine), pragma.flags, pragma.origin});
    if(syntax.endName) {
      package->endName=identifier(c,*syntax.endName);
      if(*package->endName!=package->name.back())
        c.report(DiagnosticCode::InvalidQueryShape,syntax.endName->range,
                 "package END name does not match its declaration");
    }
    statement.context.environment=SemanticEnvironment::ProceduralScalar;
    statement.context.clearLocalSymbols();
    std::map<std::string,ExternalSymbol> values;
    std::set<std::string> nonRoutines,routineNames;
    std::set<std::vector<std::string>> signatures;
    const auto bindInitializer=[&](ExprId root) {
      if(!root)return;
      std::vector<ExprId> work{root};
      std::set<ExprId> visited;
      while(!work.empty()) {
        const auto id=work.back();work.pop_back();
        if(!visited.insert(id).second)continue;
        checkStop(c);
        auto &expression=statement.expressions.at(id);
        if(expression.kind==ExprKind::Name) {
          const bool packageName=expression.name.size()==2 && expression.name.front()==package->name.back();
          if(expression.name.size()!=1 && !packageName) {
            c.report(DiagnosticCode::UnsupportedSyntax,expression.origin,
                     "package initializer external references require catalog-backed package binding");
            continue;
          }
          const auto found=values.find(expression.name.back());
          if(found==values.end()) {
            c.report(DiagnosticCode::UnknownColumn,expression.origin,
                     "package state is referenced before its declaration: "+expression.name.back());
            continue;
          }
          expression.localSymbol=found->second.symbol;
          expression.type=found->second.type;
        } else if(expression.kind!=ExprKind::Null && expression.kind!=ExprKind::Number &&
                  expression.kind!=ExprKind::String && expression.kind!=ExprKind::Boolean &&
                  expression.kind!=ExprKind::Unary && expression.kind!=ExprKind::Binary &&
                  expression.kind!=ExprKind::Case && expression.kind!=ExprKind::Cast) {
          c.report(DiagnosticCode::UnsupportedSyntax,expression.origin,
                   "package initializer needs a scalar literal or earlier package state");
          continue;
        }
        work.insert(work.end(),expression.operands.begin(),expression.operands.end());
      }
    };
    const auto lowerType=[&](const auto &input,TypeUse use) {
      auto type=lowerTypeSpec(c,input);
      auto resolved=resolveDeclaredType(type,activeProfile(),use);
      if(!resolved.error.empty())
        c.report(DiagnosticCode::InvalidQueryShape,type.origin,resolved.error);
      if(!edb && use==TypeUse::Signature && (!type.arguments.empty() || type.lengthSemantics))
        c.report(DiagnosticCode::InvalidQueryShape,type.origin,
                 "Oracle formal parameter and result types cannot contain inline size constraints");
      return std::make_pair(std::move(type),std::move(resolved.type));
    };
    for(const auto &member:syntax.declarations) {
      checkStop(c);
      BasicPackageDeclaration<std::string,std::vector<std::string>> declaration;
      declaration.name=identifier(c,member.name);
      declaration.kind=member.kind;
      declaration.deterministic=member.deterministic;
      declaration.oracleSqlMacro=member.oracleSqlMacro;
      declaration.initializer=ids.at(member.initializer);
      declaration.origin=member.origin;
      const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
      if(routine) {
        if(nonRoutines.count(declaration.name))
          c.report(DiagnosticCode::InvalidQueryShape,member.name.range,"package name collides with a state declaration");
        routineNames.insert(declaration.name);
        std::set<std::string> parameters;
        std::vector<std::string> signature{declaration.name};
        for(const auto &parameter:member.parameters) {
          checkStop(c);
          BasicPackageParameter<std::string,std::vector<std::string>> bound;
          bound.name=identifier(c,parameter.name);
          bound.mode=parameter.mode;
          bound.noCopy=parameter.noCopy;
          bound.origin=parameter.origin;
          bound.defaultValue=ids.at(parameter.defaultValue);
          auto [type,resolved]=lowerType(parameter.type,TypeUse::Signature);
          bound.type=std::move(type);
          if (declaration.oracleSqlMacro && declaration.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar &&
              oracleMacroOperandKind(bound.type.name) == OracleMacroOperandKind::Relation)
            c.report(DiagnosticCode::InvalidQueryShape, bound.type.origin,
                     "a scalar SQL macro cannot take DBMS_TF.TABLE_T");
          if(!parameters.insert(bound.name).second)
            c.report(DiagnosticCode::InvalidQueryShape,parameter.name.range,"duplicate package formal parameter");
          if((bound.noCopy && bound.mode==ParameterMode::In) ||
             (bound.defaultValue && bound.mode!=ParameterMode::In))
            c.report(DiagnosticCode::InvalidQueryShape,parameter.origin,
                     "NOCOPY requires OUT or IN OUT, and only IN parameters may have defaults");
          if (!edb) signature.push_back(bound.name);
          // Exact spellings, and the built-in NUMBER family, cannot overload on mode alone.
          std::string typeKey;
          if(resolved.family==TypeFamily::Decimal && resolved.opaqueName.empty())typeKey="NUMBER";
          else for(const auto &part:bound.type.name)typeKey+=std::to_string(part.size())+":"+part;
          signature.push_back(std::move(typeKey));
          bindInitializer(bound.defaultValue);
          declaration.parameters.push_back(std::move(bound));
        }
        if(!signatures.insert(std::move(signature)).second)
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"duplicate package routine signature");
        if(member.kind==Kind::Function) {
          auto [type,resolved]=lowerType(member.type,TypeUse::Signature);
          if (declaration.oracleSqlMacro && !oracleMacroResultTypeAllowed(type,resolved))
            c.report(DiagnosticCode::InvalidQueryShape, type.origin, "SQL_MACRO must return a character type");
          declaration.type=std::move(type);
        }
      } else {
        const bool inserted=nonRoutines.insert(declaration.name).second;
        if(!inserted || routineNames.count(declaration.name))
          c.report(DiagnosticCode::InvalidQueryShape,member.name.range,"duplicate package declaration");
        if(member.kind==Kind::Constant && !declaration.initializer)
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"package constant requires an initializer");
        bindInitializer(declaration.initializer);
        if (member.kind == Kind::RecordType) {
          std::set<std::string> fields;
          for (const auto &field : member.recordFields) {
            checkStop(c);
            auto &out = declaration.recordFields.emplace_back();
            out.name = identifier(c, field.name);
            out.origin = field.origin;
            out.type = lowerType(field.type, TypeUse::Declaration).first;
            out.initializer = ids.at(field.initializer);
            out.notNull = field.notNull;
            if (!fields.insert(out.name).second)
              c.report(DiagnosticCode::DuplicateAlias, field.name.range, "duplicate EDB package record field: " + out.name);
            if (field.notNull && (!out.initializer || statement.expressions.at(out.initializer).kind == ExprKind::Null))
              c.report(DiagnosticCode::InvalidQueryShape, field.origin, "NOT NULL record fields require a non-null initializer");
            bindInitializer(out.initializer);
          }
        } else if (member.kind == Kind::RefCursorType) {
          if (member.cursorResult) {
            auto [type, resolved] = lowerType(*member.cursorResult, TypeUse::Declaration);
            if (type.anchor == TypeAnchor::None && (resolved.family != TypeFamily::Unknown || !type.arguments.empty()))
              c.report(DiagnosticCode::InvalidQueryShape, type.origin, "EDB REF CURSOR RETURN requires a record type");
            declaration.cursorResult = std::move(type);
          }
        } else if(member.kind!=Kind::Exception) {
          auto [type,resolved]=lowerType(member.type,TypeUse::Declaration);
          declaration.type=std::move(type);
          ExternalSymbol symbol;
          symbol.name={declaration.name};
          symbol.symbol=static_cast<std::uint32_t>(package->declarations.size()+1);
          symbol.type=typeCategory(declaration.type.name,c.dialect);
          symbol.sqlType=std::make_shared<const SqlType>(std::move(resolved));
          values.emplace(declaration.name,symbol);
          statement.context.locals.push_back(std::move(symbol));
        }
      }
      package->declarations.push_back(std::move(declaration));
    }
    statement.package=std::move(package);
  }
  std::string cteKey(const std::string &name) const { return foldCteCase ? asciiUpper(name) : name; }
  std::vector<std::size_t> cteDependencyOrder(const SelectStatement &owner) {
    std::vector<std::size_t> order;
    order.reserve(owner.ctes.size());
    if (!owner.recursiveWith || c.dialect != Dialect::PostgreSQL || owner.ctes.size() < 2) {
      for (std::size_t i = 0; i < owner.ctes.size(); ++i) order.push_back(i);
      return order;
    }
    if (owner.ctes.size() > c.options.limits.queries) limit("CTE dependency count exceeded");
    std::unordered_map<std::string, std::size_t> siblings;
    for (std::size_t i = 0; i < owner.ctes.size(); ++i) {
      const auto &cte = owner.ctes[i];
      const auto name = identifier(c, cte.name);
      if (!siblings.emplace(cteKey(name), i).second) {
        c.report(DiagnosticCode::DuplicateAlias, cte.range, "duplicate CTE name: " + name);
        throw CompilationAborted{};
      }
    }
    std::vector<std::vector<std::size_t>> consumers(owner.ctes.size());
    std::vector<std::size_t> remaining(owner.ctes.size());
    const auto checkVisit = [&] {
      if (++cteDependencyVisits > c.options.limits.nodes * 4 + c.options.limits.queries)
        limit("CTE dependency traversal limit exceeded");
      if ((cteDependencyVisits & 255u) == 0) checkStop(c);
    };
    for (std::size_t index = 0; index < owner.ctes.size(); ++index) {
      std::set<std::size_t> dependencies;
      std::unordered_map<std::string, std::size_t> shadowed;
      const auto inspect = [&](const auto &self, const SelectStatement &query, std::size_t depth) -> void {
        checkVisit();
        if (depth >= c.options.limits.nesting) limit("CTE dependency nesting exceeded");
        if (query.recursiveWith)
          for (const auto &nested : query.ctes) ++shadowed[cteKey(identifier(c, nested.name))];
        for (const auto &nested : query.ctes) {
          self(self, c.ast.query(nested.query), depth + 1);
          if (!query.recursiveWith) ++shadowed[cteKey(identifier(c, nested.name))];
        }
        for (const auto &table : query.tables) {
          checkVisit();
          if (table.query) self(self, c.ast.query(table.query), depth + 1);
          else if (table.name.size() == 1) {
            const auto name = cteKey(identifier(c, table.name.front()));
            const auto candidate = siblings.find(name);
            if (candidate != siblings.end() && candidate->second != index && !shadowed.count(name))
              dependencies.insert(candidate->second);
          }
        }
        if (query.setOperation) {
          self(self, c.ast.query(query.setOperation->left), depth + 1);
          self(self, c.ast.query(query.setOperation->right), depth + 1);
        }
        if (query.source) self(self, c.ast.query(query.source), depth + 1);
        auto work = expressionInputs(query);
        std::set<ExprId> seen;
        while (!work.empty()) {
          const auto id = work.back();
          work.pop_back();
          if (!id || !seen.insert(id).second) continue;
          checkVisit();
          const auto &expression = c.ast.expression(id);
          if (expression.query) self(self, c.ast.query(expression.query), depth + 1);
          work.insert(work.end(), expression.operands.begin(), expression.operands.end());
        }
        for (const auto &nested : query.ctes) {
          const auto name = cteKey(identifier(c, nested.name));
          if (--shadowed.at(name) == 0) shadowed.erase(name);
        }
      };
      inspect(inspect, c.ast.query(owner.ctes[index].query), 0);
      remaining[index] = dependencies.size();
      for (auto dependency : dependencies) consumers[dependency].push_back(index);
    }
    std::set<std::size_t> ready;
    for (std::size_t i = 0; i < remaining.size(); ++i)
      if (!remaining[i]) ready.insert(i);
    while (!ready.empty()) {
      checkStop(c);
      const auto next = *ready.begin();
      ready.erase(ready.begin());
      order.push_back(next);
      for (auto dependent : consumers[next])
        if (--remaining[dependent] == 0) ready.insert(dependent);
    }
    if (order.size() != owner.ctes.size()) {
      const auto first = std::find_if(remaining.begin(), remaining.end(), [](auto count) { return count != 0; });
      c.report(DiagnosticCode::UnsupportedSyntax, owner.ctes[first - remaining.begin()].range,
               "mutual recursion between PostgreSQL WITH items is not supported");
      throw CompilationAborted{};
    }
    return order;
  }
  void bindCteTraversal(const CommonTableExpression &syntax, const ModelSelect &owner, ModelSelect::CTE &cte,
                        TableDefinition &definition, const std::unordered_map<ExprId, ExprId> &ids) {
    const auto &query = c.model.queries.at(cte.query - 1);
    const auto range = syntax.search ? syntax.search->origin : syntax.cycle->origin;
    if (!query.setOperation || !query.setOperation->recursive)
      c.report(DiagnosticCode::InvalidQueryShape, range, "SEARCH and CYCLE require a recursive UNION CTE");
    else if (c.model.queries.at(query.setOperation->left - 1).setOperation ||
             c.model.queries.at(query.setOperation->right - 1).setOperation)
      c.report(DiagnosticCode::InvalidQueryShape, range, "SEARCH and CYCLE require two SELECT operands without nested set operations");
    std::set<std::string> original, generated;
    for (const auto &column : definition.columns) original.insert(column.name);
    const auto keys = [&](const std::vector<NamePart> &written) {
      std::set<std::string> seen;
      auto names = qualified(c, written);
      for (std::size_t i = 0; i < names.size(); ++i) {
        if (!seen.insert(names[i]).second)
          c.report(DiagnosticCode::DuplicateAlias, written[i].range, "recursive traversal key is specified more than once");
        if (definition.complete && !original.count(names[i]))
          c.report(DiagnosticCode::UnknownColumn, written[i].range, "traversal key is not an output column of the recursive CTE");
      }
      return names;
    };
    const auto add = [&](const NamePart &written, SqlType type) {
      auto name = identifier(c, written);
      if (original.count(name) || !generated.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, written.range, "generated traversal column conflicts with another CTE output column");
      else if (definition.arityKnown) {
        chargeColumns(1);
        definition.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
      }
      return name;
    };
    const auto record = [](bool array) {
      SqlType type;
      type.opaqueName = {"pg_catalog", "record"};
      type.arrayDimensions = array ? 1 : 0;
      type.nullability = Nullability::NotNull;
      return type;
    };
    if (syntax.search) {
      const auto &entry = *syntax.search;
      cte.search = BasicCteSearch<std::string>{entry.order, keys(entry.keys),
          add(entry.sequenceColumn, record(entry.order == CteSearchOrder::DepthFirst)), entry.origin};
    }
    if (syntax.cycle) {
      const auto &entry = *syntax.cycle;
      const auto marked = ids.at(entry.markValue), normal = ids.at(entry.defaultValue);
      auto type = marked && normal ? postgresCycleMarkType(c, owner.expressions.at(marked), owner.expressions.at(normal)) :
          categoryType(ValueType::Boolean, Nullability::NotNull);
      cte.cycle = BasicCteCycle<std::string>{keys(entry.keys), add(entry.markColumn, std::move(type)),
          add(entry.pathColumn, record(true)), marked, normal, entry.origin};
    }
  }
  std::vector<ExprId> expressionInputs(const SelectStatement &s) {
    std::vector<ExprId> work = s.distinctOn;
    if (s.vitessRows) work.push_back(s.vitessRows);
    if (s.sqlServerCreateStatistics)
      work.push_back(s.sqlServerCreateStatistics->filter);
    if (s.postgresStatistics)
      for (const auto &element : s.postgresStatistics->elements) work.push_back(element.expression);
    for (const auto &cte : s.ctes)
      if (cte.cycle) {
        work.push_back(cte.cycle->markValue);
        work.push_back(cte.cycle->defaultValue);
      }
    if (s.hierarchy) {
      work.push_back(s.hierarchy->startWith);
      work.push_back(s.hierarchy->connectBy);
    }
    if (s.sqlServerOutput) {
      work.push_back(s.sqlServerOutput->rowName);
      work.push_back(s.sqlServerOutput->rootName);
      work.push_back(s.sqlServerOutput->schemaNamespace);
    }
    for (const auto &window : s.namedWindows)
      work.insert(work.end(), window.keys.begin(), window.keys.end());
    for (auto argument : s.arguments)
      work.push_back(argument);
    if (s.transaction) {
      if (s.transaction->tiDbSnapshot) work.push_back(s.transaction->tiDbSnapshot->timestamp);
      work.push_back(s.transaction->cockroachTimestamp);
    }
    if (s.sqlServerExecute) {
      work.push_back(s.sqlServerExecute->returnStatus);
      work.push_back(s.sqlServerExecute->moduleVariable);
      if (const auto &dynamic = s.sqlServerExecute->dynamic) {
        work.insert(work.end(), dynamic->command.begin(), dynamic->command.end());
        work.push_back(dynamic->principal);
      }
    }
    if (s.tiDbIndexAdvisor)
      work.push_back(s.tiDbIndexAdvisor->queryText);
    if (s.prepared) {
      work.push_back(s.prepared->source);
      work.insert(work.end(), s.prepared->arguments.begin(), s.prepared->arguments.end());
    }
    for (const auto &binding : s.couchbaseBindings) work.push_back(binding.value);
    if (s.couchbaseInsert) {
      work.push_back(s.couchbaseInsert->key);
      work.push_back(s.couchbaseInsert->value);
      work.push_back(s.couchbaseInsert->options);
    }
    if (s.target && s.target->couchbaseSource)
      work.push_back(s.target->couchbaseSource->keys);
    for (const auto &term : s.couchbaseUpdates) {
      work.push_back(term.target);
      work.push_back(term.value);
      work.push_back(term.when);
    }
    for (const auto &p : s.projections) {
      work.push_back(p.expression);
      for (const auto &replacement : p.replacements) work.push_back(replacement.expression);
    }
    for (const auto &t : s.tables) {
      if (!t.lateralLeft || t.jsonTable || t.postgresTableFunction || t.postgresJsonTable || t.oracleRowSource ||
          t.trinoUnnest || t.googleSqlUnnest || t.sparkGenerator || t.firebirdProcedure || t.redshiftSuperSource)
        work.push_back(t.condition);
      if (t.jsonTable) work.push_back(t.jsonTable->document);
      if (t.postgresJsonTable) {
        work.push_back(t.postgresJsonTable->document);
        work.push_back(t.postgresJsonTable->onError.fallback);
        for (const auto &argument : t.postgresJsonTable->passing) work.push_back(argument.value);
        const auto collectDefaults = [&](const auto &walk, const auto &columns) -> void {
          for (const auto &column : columns) {
            work.push_back(column.onEmpty.fallback);
            work.push_back(column.onError.fallback);
            if (!column.children.empty()) walk(walk, column.children);
          }
        };
        collectDefaults(collectDefaults, t.postgresJsonTable->columns);
      }
      if (t.sqliteJsonWalk)
        work.insert(work.end(), t.sqliteJsonWalk->arguments.begin(), t.sqliteJsonWalk->arguments.end());
      if (t.trinoUnnest)
        work.insert(work.end(), t.trinoUnnest->arguments.begin(), t.trinoUnnest->arguments.end());
      if (t.snowflakeFlatten) {
        work.push_back(t.snowflakeFlatten->input);
        work.push_back(t.snowflakeFlatten->path);
      }
      if (t.googleSqlUnnest) work.push_back(t.googleSqlUnnest->expression);
      if (t.redshiftSuperSource) work.push_back(t.redshiftSuperSource->input);
      if (t.couchbaseSource) {
        work.push_back(t.couchbaseSource->expression);
        work.push_back(t.couchbaseSource->keys);
      }
      if (t.sparkGenerator)
        work.insert(work.end(), t.sparkGenerator->arguments.begin(), t.sparkGenerator->arguments.end());
      if (t.firebirdProcedure)
        work.insert(work.end(), t.firebirdProcedure->arguments.begin(), t.firebirdProcedure->arguments.end());
      work.push_back(t.derbyTableFunction);
      if (t.tiDbSnapshot) work.push_back(t.tiDbSnapshot->timestamp);
      if (t.snowflakeTimeTravel) work.push_back(t.snowflakeTimeTravel->value);
      if (t.hsqlDbHistory) {
        work.push_back(t.hsqlDbHistory->lower);
        work.push_back(t.hsqlDbHistory->upper);
      }
      if (t.netezzaTimeTravel) {
        work.push_back(t.netezzaTimeTravel->lower);
        work.push_back(t.netezzaTimeTravel->upper);
      }
      if (t.doltRevision) work.push_back(t.doltRevision->expression);
      if (t.oracleFlashback) {
        if (t.oracleFlashback->asOf) work.push_back(t.oracleFlashback->asOf->value);
        if (t.oracleFlashback->versions) {
          work.push_back(t.oracleFlashback->versions->lower);
          work.push_back(t.oracleFlashback->versions->upper);
        }
      }
      if (t.h2RowFunction)
        for (const auto argument : t.h2RowFunction->arguments) work.push_back(argument);
      if (t.oracleRowSource) work.push_back(t.oracleRowSource->value);
      if (t.spannerChangeRead)
        for (const auto &argument : t.spannerChangeRead->arguments)
          work.push_back(argument.expression);
      if (t.postgresTableFunction)
        for (const auto &member : t.postgresTableFunction->members)
          work.push_back(member.call);
      if (t.sqlServerFunction) {
        work.push_back(t.sqlServerFunction->xmlReceiver);
        work.insert(work.end(), t.sqlServerFunction->arguments.begin(), t.sqlServerFunction->arguments.end());
        for (const auto &column : t.sqlServerFunction->columns) work.push_back(column.path);
      }
      if (t.pivot)
        for (const auto &bucket:t.pivot->buckets)
          work.insert(work.end(),bucket.values.begin(),bucket.values.end());
      if (t.unpivot) for (const auto &input:t.unpivot->inputs)
        work.insert(work.end(),input.labels.begin(),input.labels.end());
    }
    if (s.manticoreOptions)
      for (const auto &option : *s.manticoreOptions) work.push_back(option.value);
    if (s.inspection) {
      work.push_back(s.inspection->pattern);
      work.push_back(s.inspection->escape);
      if (s.inspection->doltRevision) work.push_back(s.inspection->doltRevision->expression);
    }
    if (s.vitessShow) {
      work.push_back(s.vitessShow->pattern);
      work.push_back(s.vitessShow->filter);
    }
    if (s.trinoSession) work.push_back(s.trinoSession->value);
    if (s.athenaUnload)
      for (const auto &property : s.athenaUnload->properties) work.push_back(property.value);
    if (s.pragma) work.push_back(s.pragma->argument);
    if (s.sqliteMaintenance) work.push_back(s.sqliteMaintenance->filename);
    if (s.trigger) work.push_back(s.trigger->when);
    if(s.package)for(const auto &declaration:s.package->declarations) {
      work.push_back(declaration.initializer);
      for(const auto &parameter:declaration.parameters)work.push_back(parameter.defaultValue);
      for (const auto &field : declaration.recordFields) work.push_back(field.initializer);
    }
    work.push_back(s.prewhere);
    work.push_back(s.qualify);
    if (s.teradataSample)
      for (const auto &group : s.teradataSample->groups) work.push_back(group.predicate);
    if (s.exasolSkyline) {
      for (const auto &term : s.exasolSkyline->terms) work.push_back(term.expression);
      work.insert(work.end(), s.exasolSkyline->partitionBy.begin(), s.exasolSkyline->partitionBy.end());
    }
    if (s.tdengineWindow) {
      work.insert(work.end(), s.tdengineWindow->keys.begin(), s.tdengineWindow->keys.end());
      work.insert(work.end(), s.tdengineWindow->fillValues.begin(), s.tdengineWindow->fillValues.end());
    }
    if (s.questDbLatest) {
      work.push_back(s.questDbLatest->timestamp);
      work.insert(work.end(), s.questDbLatest->keys.begin(), s.questDbLatest->keys.end());
    }
    if (s.questDbSample)
      for (const auto &fill : s.questDbSample->fill) work.push_back(fill.value);
    work.push_back(s.systemTime);
    if (s.druidIngestion) {
      work.push_back(s.druidIngestion->overwriteWhere);
      for (const auto &key : s.druidIngestion->clusteredBy) work.push_back(key.expression);
    }
    if (s.cqlRead) work.push_back(s.cqlRead->perPartitionLimit);
    if (s.cqlWrite) {
      work.push_back(s.cqlWrite->ttl);
      work.push_back(s.cqlWrite->timestamp);
    }
    work.push_back(s.verticaProjectionSegmentation);
    if (s.limitBy) {
      work.push_back(s.limitBy->count);
      work.push_back(s.limitBy->offset);
      work.insert(work.end(), s.limitBy->keys.begin(), s.limitBy->keys.end());
      for (const auto &item : s.limitBy->order) work.push_back(item.expression);
    }
    work.push_back(s.where);
    if (s.rowPolicy) work.push_back(s.rowPolicy->check);
    work.push_back(s.having);
    work.push_back(s.limit.count);
    work.push_back(s.limit.offset);
    work.push_back(s.sqlAnywhereStartAt);
    if (s.ksqlQuery && s.ksqlQuery->partition) {
      const auto &keys = s.ksqlQuery->partition->keys;
      work.insert(work.end(), keys.begin(), keys.end());
    }
    work.push_back(s.cubridOrderFilter);
    if (s.cubridIndexHints)
      for (const auto &index : s.cubridIndexHints->indexes)
        work.insert(work.end(), {index.keyLimit.count, index.keyLimit.offset});
    if (s.limit.rowNumberRange)
      work.insert(work.end(), {s.limit.rowNumberRange->first, s.limit.rowNumberRange->last});
    for (auto id : s.groupBy)
      work.push_back(id);
    for (const auto &o : s.orderBy) {
      work.push_back(o.expression);
      if (const auto &fill = o.clickHouseFill)
        work.insert(work.end(), {fill->from, fill->to, fill->step, fill->staleness});
    }
    if (s.sparkPartitioning) {
      work.insert(work.end(), s.sparkPartitioning->keys.begin(), s.sparkPartitioning->keys.end());
      for (const auto &key : s.sparkPartitioning->localOrder) work.push_back(key.expression);
    }
    if (s.clickHouseInterpolation)
      for (const auto &item : s.clickHouseInterpolation->items)
        work.insert(work.end(), {item.target, item.expression});
    for (const auto &row : s.rows)
      for (auto e : row)
        work.push_back(e);
    auto assignmentWork = [&](const std::vector<Assignment> &assignments) {
      for (const auto &a : assignments) {
        work.push_back(a.value);
        work.push_back(a.sqlServerVariable);
        for (auto t : a.targets)
          work.push_back(t);
      }
    };
    assignmentWork(s.assignments);
    if (s.fabricCopy)
      for (const auto &column : s.fabricCopy->columns) work.push_back(column.defaultValue);
    for (const auto &arm : s.conflicts) {
      assignmentWork(arm.assignments);
      for (const auto &target : arm.targets) work.push_back(target.expression);
      work.push_back(arm.targetWhere);
      work.push_back(arm.where);
    }
    if (s.oracleMultiInsert)
      for (const auto &branch : s.oracleMultiInsert->branches) {
        work.push_back(branch.condition);
        for (const auto &target : branch.targets)
          work.insert(work.end(), target.values.begin(), target.values.end());
      }
    const auto collectPortion = [&](const std::optional<Db2BusinessPortion> &portion) {
      if (!portion) return;
      work.push_back(portion->from);
      work.push_back(portion->to);
    };
    collectPortion(s.db2BusinessPortion);
    work.push_back(s.mergeOn);
    for (const auto &clause : s.mergeClauses) {
      collectPortion(clause.db2BusinessPortion);
      work.push_back(clause.condition);
      work.push_back(clause.deleteWhere);
      if (clause.db2Signal) work.push_back(clause.db2Signal->message);
      work.insert(work.end(), clause.values.begin(), clause.values.end());
      assignmentWork(clause.assignments);
    }
    for (const auto &p : s.returning)
      work.push_back(p.expression);
    if (s.outputInto)
      for (const auto &p:s.outputInto->projections) work.push_back(p.expression);
    for (auto e : s.returningInto)
      work.push_back(e);
    work.insert(work.end(), s.oracleBulkSelectInto.begin(), s.oracleBulkSelectInto.end());
    for (const auto &r : s.relations)
      if (!lowerLateralAsApply(s, r)) work.push_back(r.condition);
    if (s.ddl)
      collectDdlExpressions(*s.ddl, work);
    return work;
  }
  void lowerPostgresTrigger(const TriggerSyntax &syntax, ModelTrigger &trigger, SourceRange origin) {
    const auto &in = *syntax.postgres;
    auto native = std::make_shared<BasicPostgresTrigger<std::string, std::vector<std::string>>>();
    native->events = in.events;
    native->function = qualified(c, in.function);
    native->referencedTable = qualified(c, in.referencedTable);
    native->functionOrigin = in.functionOrigin;
    native->referencedTableOrigin = in.referencedTableOrigin;
    native->arguments = in.arguments;
    native->replace = in.replace;
    native->constraint = in.constraint;
    native->useProcedureKeyword = in.useProcedureKeyword;
    native->deferrable = in.deferrable;
    native->initiallyDeferred = in.initiallyDeferred;
    native->cascade = in.cascade;
    for (const auto &table : in.transitionTables)
      native->transitionTables.push_back({table.oldRow, identifier(c, table.name)});
    if (!native->referencedTable.empty() && catalog &&
        !catalog->findTable(names, native->referencedTable) &&
        catalog->tableLookupComplete(names, native->referencedTable))
      c.report(DiagnosticCode::UnknownTable, native->referencedTableOrigin,
               "constraint trigger reference table not found in supplied catalog");
    if (!native->function.empty()) {
      auto candidates = catalog ? catalog->findRoutines(names, native->function, false)
                                : std::vector<RoutineDefinition>{};
      for (const auto &routine : names.routines) {
        const auto &path = native->function;
        if (!routine.procedure && routine.packageName.empty() &&
            routine.database == (path.size() == 3 ? path[0] : names.database) &&
            routine.schema == (path.size() > 1 ? path[path.size() - 2] : names.schema) &&
            routine.name == path.back())
          candidates.push_back(routine);
      }
      const auto usable = [](const auto &routine) {
        return routine.maxArguments == 0 &&
            (routine.kind == RoutineKind::TriggerFunction || routine.kind == RoutineKind::Unknown);
      };
      if (!candidates.empty() && std::none_of(candidates.begin(), candidates.end(), usable))
        c.report(DiagnosticCode::InvalidQueryShape, native->functionOrigin,
                 "trigger target must be a zero-argument function returning trigger");
      const auto builtin = builtinOperator(c.dialect, native->function, {}, 0);
      if (candidates.empty() && (!builtin || builtin->kind != RoutineKind::TriggerFunction) &&
          catalog && catalog->routineLookupComplete(names, native->function, false))
        c.report(DiagnosticCode::UnknownRoutine, native->functionOrigin,
                 "PostgreSQL trigger function not found in supplied catalog");
    }
    if (trigger.drop && trigger.target.empty())
      c.report(DiagnosticCode::InvalidQueryShape, origin, "DROP TRIGGER requires its owning relation");
    trigger.postgres = std::move(native);
  }
  bool lowerLateralAsApply(const Statement &s, const Relation &r) const {
    if (!r.lateral || r.implicitLateral || c.dialect == Dialect::Trino ||
        c.dialect == Dialect::GoogleSql || c.dialect == Dialect::SparkSql || c.dialect == Dialect::Snowflake)
      return false;
    const auto &right = s.relations.at(r.right - 1);
    return right.left || (!s.tables.at(right.table).postgresTableFunction && !s.tables.at(right.table).postgresJsonTable);
  }
  Visible lateralInputs(const Statement &s, RelationId root, std::size_t built) {
    Visible inputs;
    std::vector<RelationId> work{root};
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      const auto &relation = s.relations.at(id - 1);
      if (relation.left) {
        work.push_back(relation.right);
        work.push_back(relation.left);
      } else {
        if (relation.table >= built) limit("lateral scope references an unbound input");
        inputs.push_back(relation.table);
      }
    }
    return inputs;
  }
  Visible lateralTableInputs(const Statement &s, const TableSource &table, std::size_t built) {
    auto inputs = table.lateralOuter ? lateralInputs(s, table.lateralOuter, built) : Visible{};
    if (table.lateralLeft) {
      auto joined = lateralInputs(s, table.lateralLeft, built);
      inputs.insert(inputs.end(), joined.begin(), joined.end());
    }
    return inputs;
  }
  void validateRowSourceArgument(const ModelStatement &query, ExprId root,
                                 const std::unordered_set<std::size_t> &forbiddenTables,
                                 std::string_view operation = "UNNEST") {
    const auto refersToLeft = [&](const auto &binding) {
      return binding && binding->scope == query.id && forbiddenTables.count(binding->table);
    };
    const auto checkCorrelation = [&](const ModelExpression &value) {
      if (refersToLeft(value.binding) || refersToLeft(value.rowBinding) ||
          std::any_of(value.coalescedBindings.begin(), value.coalescedBindings.end(),
                      [&](const auto &binding) { return binding.scope == query.id && forbiddenTables.count(binding.table); }))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "RIGHT or FULL JOIN cannot correlate UNNEST with its left input");
    };
    std::vector<QueryId> nested;
    std::vector<ExprId> work{root};
    while (!work.empty()) {
      checkStop(c);
      const auto &value = query.expressions.at(work.back());
      work.pop_back();
      checkCorrelation(value);
      if (!forbiddenTables.empty() && value.query) nested.push_back(value.query);
      const auto kind = callKind(value, c.dialect);
      if (value.kind == ExprKind::Window || kind == RoutineKind::Aggregate || kind == RoutineKind::Window)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 std::string(operation) + " arguments cannot contain aggregate or window functions");
      work.insert(work.end(), value.operands.begin(), value.operands.end());
    }
    std::unordered_set<QueryId> seen;
    while (!nested.empty()) {
      checkStop(c);
      const auto id = nested.back();
      nested.pop_back();
      if (!id || id > c.model.queries.size() || id == query.id || !seen.insert(id).second) continue;
      const auto &scope = c.model.queries.at(id - 1);
      for (const auto &value : scope.expressions) {
        checkStop(c);
        checkCorrelation(value);
        if (value.query) nested.push_back(value.query);
      }
      for (const auto &table : scope.tables) {
        checkStop(c);
        if (table.query) nested.push_back(table.query);
      }
      if (scope.setOperation) {
        nested.push_back(scope.setOperation->left);
        nested.push_back(scope.setOperation->right);
      }
    }
  }
  SqlType earlyRowSourceType(const ModelStatement &query, ExprId id, std::size_t depth = 0) {
    if (depth >= 32) return {};
    checkStop(c);
    const auto &value = query.expressions.at(id);
    if (value.sqlType) return c.model.types.get(value.sqlType);
    if (value.kind == ExprKind::NamedArgument) return earlyRowSourceType(query, value.operands.front(), depth + 1);
    const bool google = c.dialect == Dialect::GoogleSql;
    const bool spark = c.dialect == Dialect::SparkSql;
    const bool redshift = c.options.extension == SqlExtension::Redshift;
    if (google && value.query && c.model.queries.at(value.query - 1).googleSqlValueTable &&
        (value.kind == ExprKind::Subquery || value.kind == ExprKind::ArrayConstructor)) {
      auto type = googleSqlEarlyValueType(c.model.queries.at(value.query - 1), depth + 1);
      if (value.kind == ExprKind::ArrayConstructor && !type.arrayDimensions) ++type.arrayDimensions;
      return type;
    }
    if (value.castType) {
      const auto type = resolveDeclaredType(*value.castType,
          (google || spark || redshift || c.options.extension == SqlExtension::SapAse ||
           c.options.extension == SqlExtension::Yellowbrick) ?
              activeProfile() : DialectProfile{Dialect::Trino}, TypeUse::Cast);
      if (type.error.empty()) return type.type;
      return {};
    }
    if (redshift && value.kind == ExprKind::Call && !value.routineResolved) {
      const auto op = builtinOperator(activeProfile(), value.name, value.nameQuoted, value.argumentCount());
      if (op && op->nativeProfile == SqlExtension::Redshift && op->nativeResult) return *op->nativeResult;
    }
    if (redshift && value.kind == ExprKind::Subscript && !value.operands.empty()) {
      auto type = earlyRowSourceType(query, value.operands.front(), depth + 1);
      if (type.flavor != "redshift-super") return {};
      type.nullability = Nullability::Nullable;
      return type;
    }
    const auto trinoField = [&](SqlType type, const std::string &name) -> SqlType {
      if (type.arrayDimensions || !type.structured || type.structured->kind != StructuredTypeKind::Row) return {};
      const auto &shape = *type.structured;
      const auto sameName = [&](const auto &actual) { return asciiUpper(actual) == asciiUpper(name); };
      const auto field = std::find_if(shape.names.begin(), shape.names.end(), sameName);
      if (field == shape.names.end() || std::any_of(std::next(field), shape.names.end(), sameName)) return {};
      return shape.fields.at(static_cast<std::size_t>(field - shape.names.begin()));
    };
    if (value.kind == ExprKind::TrinoRowField)
      return trinoField(earlyRowSourceType(query, value.operands.front(), depth + 1), value.name.front());
    if (c.dialect == Dialect::Trino && value.kind == ExprKind::Subscript) {
      auto type = earlyRowSourceType(query, value.operands.front(), depth + 1);
      if (type.arrayDimensions) {
        --type.arrayDimensions;
        return type;
      }
      if (!type.structured) return {};
      const auto &shape = *type.structured;
      if (shape.kind == StructuredTypeKind::Map) return shape.fields.at(1);
      const auto &index = query.expressions.at(value.operands.at(1));
      if (index.kind != ExprKind::Number) return {};
      std::size_t position = 0;
      const auto *end = index.value.data() + index.value.size();
      const auto parsed = std::from_chars(index.value.data(), end, position);
      if (parsed.ec != std::errc{} || parsed.ptr != end || !position || position > shape.fields.size()) return {};
      return shape.fields[position - 1];
    }
    if (value.binding && value.binding->scope == query.id) {
      const auto &binding = *value.binding;
      const auto &definition = query.tables.at(binding.table).definition;
      if (definition && binding.column < definition->columns.size()) {
        const auto &column = definition->columns[binding.column];
        auto type = column.sqlType ? *column.sqlType : categoryType(column.type);
        if (value.redshiftSuperColumnParts) type.nullability = Nullability::Nullable;
        if (value.trinoRowColumnParts)
          for (std::size_t i = value.trinoRowColumnParts; i < value.name.size(); ++i)
            type = trinoField(std::move(type), value.name[i]);
        return type;
      }
    }
    if (value.kind == ExprKind::Row) {
      auto shape = std::make_shared<StructuredSqlType>();
      shape->kind = StructuredTypeKind::Row;
      if (google || spark) shape->names = value.name;
      shape->names.resize(value.operands.size());
      for (const auto field : value.operands) shape->fields.push_back(earlyRowSourceType(query, field, depth + 1));
      SqlType row;
      row.structured = std::move(shape);
      return row;
    }
    if (spark && value.kind == ExprKind::Call && value.name.size() == 1 &&
        (asciiUpper(value.name.front()) == "MAP" || asciiUpper(value.name.front()) == "NAMED_STRUCT")) {
      std::vector<SqlType> arguments;
      for (const auto item : value.operands) arguments.push_back(earlyRowSourceType(query, item, depth + 1));
      return sparkConstructedType(query, value, arguments).value_or(SqlType{});
    }
    if (!google && !spark && trinoMapConstructor(value)) {
      if (!value.operands.empty() && value.operands.size() != 2) return {};
      auto shape = std::make_shared<StructuredSqlType>();
      shape->kind = StructuredTypeKind::Map;
      for (const auto operand : value.operands) {
        auto field = earlyRowSourceType(query, operand, depth + 1);
        if (field.arrayDimensions) --field.arrayDimensions;
        else field = {};
        shape->fields.push_back(std::move(field));
      }
      shape->fields.resize(2);
      SqlType map;
      map.structured = std::move(shape);
      return map;
    }
    if (c.dialect == Dialect::Trino && (value.kind == ExprKind::Case ||
        (value.kind == ExprKind::Call && value.name.size() == 1 && asciiUpper(value.name.front()) == "COALESCE"))) {
      std::vector<ExprId> branches;
      if (value.kind == ExprKind::Case && !value.operands.empty()) {
        for (std::size_t i = value.value == "simple" ? 2 : 1; i + 1 < value.operands.size(); i += 2)
          branches.push_back(value.operands[i]);
        branches.push_back(value.operands.back());
      } else branches = value.operands;
      std::shared_ptr<StructuredSqlType> shape;
      for (const auto branch : branches) {
        auto type = earlyRowSourceType(query, branch, depth + 1);
        if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
        if (!type.structured || type.structured->kind != StructuredTypeKind::Row || type.arrayDimensions) return {};
        if (!shape) {
          shape = std::make_shared<StructuredSqlType>(*type.structured);
          continue;
        }
        const auto &other = *type.structured;
        if (shape->fields.size() != other.fields.size()) return {};
        for (std::size_t i = 0; i < shape->fields.size(); ++i) {
          if (i < shape->names.size() && (i >= other.names.size() ||
              asciiUpper(shape->names[i]) != asciiUpper(other.names[i]))) shape->names[i].clear();
          auto &field = shape->fields[i];
          if (field != other.fields[i] && !trinoWidenIntegers(field, other.fields[i])) field = {};
        }
      }
      SqlType result;
      result.structured = std::move(shape);
      return result;
    }
    if (value.kind == ExprKind::ArrayConstructor && !value.query) {
      std::optional<SqlType> element;
      for (const auto item : value.operands) {
        auto type = earlyRowSourceType(query, item, depth + 1);
        if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
        if (!type.structured && !type.arrayDimensions && type.family == TypeFamily::Unknown && type.opaqueName.empty())
          return {};
        if (!element) element = std::move(type);
        else if (trinoWidenIntegers(*element, type)) continue;
        else if (element->arrayDimensions != type.arrayDimensions ||
                 bool(element->structured) != bool(type.structured) ||
                 (element->structured && (element->structured->kind != type.structured->kind ||
                                          element->structured->names != type.structured->names)))
          return {};
      }
      auto array = element.value_or(categoryType(google ? ValueType::Integer : ValueType::Null));
      if (!element && google) array.bits = 64;
      ++array.arrayDimensions;
      return array;
    }
    switch (value.kind) {
    case ExprKind::Number:
      if (spark) return sparkNumericType(value.value, c.options.extension == SqlExtension::Hive).type;
      if (google) {
        SqlType type;
        type.family = googleSqlIntegerToken(value.value) ? TypeFamily::Integer : TypeFamily::Floating;
        type.bits = 64;
        return type;
      }
      return value.value.find_first_not_of("0123456789") == std::string::npos
          ? trinoIntegerLiteralType(value.value) : categoryType(ValueType::Decimal);
    case ExprKind::Unary:
      if ((value.value == "-" || value.value == "+") && value.operands.size() == 1) {
        const auto &operand = query.expressions.at(value.operands.front());
        if (google || spark) return earlyRowSourceType(query, value.operands.front(), depth + 1);
        if (operand.kind == ExprKind::Number &&
            operand.value.find_first_not_of("0123456789") == std::string::npos)
          return trinoIntegerLiteralType(operand.value, value.value == "-");
      }
      return categoryType(value.type);
    case ExprKind::String: return categoryType(ValueType::String);
    case ExprKind::Boolean: return categoryType(ValueType::Boolean);
    case ExprKind::BinaryLiteral: return categoryType(ValueType::Binary);
    case ExprKind::Null: return categoryType(ValueType::Null);
    default: return categoryType(value.type);
    }
  }
  std::shared_ptr<const ModelGoogleSqlValueTable> googleSqlValueFields(
      const ModelStatement &query, GoogleSqlValueTableSyntax syntax, const Visible &visible, const Shape &shape) {
    auto result = std::make_shared<ModelGoogleSqlValueTable>();
    result->syntax = syntax;
    const auto append = [&](ModelGoogleSqlValueTable::Field field) {
      if (result->fields.size() >= c.options.limits.columnsPerQuery)
        limit("GoogleSQL value table field limit exceeded");
      chargeColumns(1);
      result->fields.push_back(std::move(field));
    };
    for (const auto &projection : query.projections) {
      checkStop(c);
      const auto &expression = query.expressions.at(projection.expression);
      if (expression.kind != ExprKind::Star) {
        auto name = projection.alias;
        if (name.empty() && expression.kind == ExprKind::Name && !expression.name.empty()) name = expression.name.back();
        append({std::move(name), projection.expression, {}});
        continue;
      }
      if (expression.name.empty()) {
        result->arityKnown &= shape.arityKnown;
        for (const auto &column : shape.columns)
          if (!column.hidden) append({column.name, 0, column.bindings});
      } else {
        const std::vector<std::string> qualifier(expression.name.begin(), expression.name.end() - 1);
        bool found = false;
        for (const auto index : visible) {
          checkStop(c);
          if (!matchesTable(query, index, qualifier)) continue;
          const auto &table = query.tables[index];
          found = true;
          result->arityKnown &= table.definition && table.definition->arityKnown;
          if (!table.definition) continue;
          for (std::size_t i = 0; i < table.definition->columns.size(); ++i) {
            const auto &column = table.definition->columns[i];
            if (column.hidden || (table.googleSqlUnnest && table.googleSqlUnnest->offsetColumn == i)) continue;
            append({column.name, 0, {{index, i, query.id}}});
          }
        }
        result->arityKnown &= found;
      }
    }
    if (syntax.mode == GoogleSqlSelectAs::Value && result->arityKnown && result->fields.size() != 1)
      c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, "GoogleSQL SELECT AS VALUE requires exactly one output column");
    return result;
  }

  SqlType googleSqlEarlyValueType(const ModelStatement &query, std::size_t depth = 0) {
    if (!query.googleSqlValueTable || depth >= 32) return {};
    checkStop(c);
    if (query.setOperation)
      return googleSqlEarlyValueType(c.model.queries.at(query.setOperation->left - 1), depth + 1);
    const auto &table = *query.googleSqlValueTable;
    if (!table.arityKnown) return {};
    const auto earlyType = [&](const ModelGoogleSqlValueTable::Field &field) {
      if (field.expression) return earlyRowSourceType(query, field.expression, depth + 1);
      if (field.bindings.empty()) return SqlType{};
      const auto &binding = field.bindings.front();
      const auto &definition = query.tables.at(binding.table).definition;
      if (!definition || binding.column >= definition->columns.size()) return SqlType{};
      const auto &column = definition->columns[binding.column];
      return column.sqlType ? *column.sqlType : categoryType(column.type);
    };
    if (table.syntax.mode == GoogleSqlSelectAs::Value)
      return table.fields.size() == 1 ? earlyType(table.fields.front()) : SqlType{};
    auto row = std::make_shared<StructuredSqlType>();
    row->kind = StructuredTypeKind::Row;
    for (const auto &field : table.fields) {
      row->names.push_back(field.name);
      row->fields.push_back(earlyType(field));
    }
    SqlType type;
    type.structured = std::move(row);
    return type;
  }

  void bindSparkGenerator(ModelStatement &query, const Statement &statement, const TableSource &table,
                            ModelTable &output, const std::unordered_map<ExprId, ExprId> &ids, std::size_t tableOffset,
                            const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.sparkGenerator;
    const auto site = source.site == SparkGeneratorSite::LateralView ? "LATERAL VIEW" : "table-valued function";
    auto view = std::make_shared<ModelSparkGenerator>();
    view->syntax = {qualified(c, source.function), source.kind, source.site, source.arguments, source.outer,
                    source.outerFunction, source.origin};
    view->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : view->argumentTables) index += tableOffset;
    const auto shape = shapeForTables(query, view->argumentTables);
    for (auto &argument : view->syntax.arguments) {
      argument = ids.at(argument);
      bind(query, argument, view->argumentTables, false, ctes, outer, pendingQueries, shape);
      validateRowSourceArgument(query, argument, {}, site);
    }
    TableDefinition definition;
    definition.name = output.alias;
    definition.complete = definition.arityKnown = false;
    if (view->syntax.kind != SparkGeneratorKind::Custom) {
      std::vector<SqlType> arguments;
      arguments.reserve(view->syntax.arguments.size());
      for (const auto argument : view->syntax.arguments) arguments.push_back(earlyRowSourceType(query, argument));
      if (auto columns = sparkGeneratorColumns(query, view->syntax, arguments, c.options.extension)) {
        if (columns->size() > c.options.limits.columnsPerQuery) limit("row generator output column limit exceeded");
        definition.columns = std::move(*columns);
        definition.complete = definition.arityKnown = true;
      }
    } else {
      const auto &name = view->syntax.function;
      const auto &arguments = view->syntax.arguments;
      const auto named = namedActuals(query, arguments);
      const auto builtin = builtinOperator(c.dialect, name, {}, arguments.size());
      const auto candidates = catalog ? catalog->findRoutines(names, name, false) : std::vector<RoutineDefinition>{};
      const RoutineDefinition *selected = nullptr;
      std::size_t matches = 0;
      bool knownTableFunction = false, matchingArity = false, uncertain = false;
      for (const auto &routine : candidates) {
        checkStop(c);
        uncertain |= routine.kind == RoutineKind::Unknown;
        if (routine.kind != RoutineKind::TableFunction) continue;
        knownTableFunction = true;
        if (arguments.size() < routine.minArguments || (!routine.variadic && arguments.size() > routine.maxArguments))
          continue;
        matchingArity = true;
        if (!namedActualsMatch(routine, named)) continue;
        ++matches;
        selected = &routine;
      }
      if (matches == 1 && selected->tableResult) {
        definition = *selected->tableResult;
        definition.name = output.alias;
      } else if (!matches && !uncertain) {
        if (knownTableFunction)
          c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
                   source.origin, "row generator arguments do not match the table function");
        else if ((builtin && builtin->kind != RoutineKind::TableFunction) || !candidates.empty())
          c.report(DiagnosticCode::InvalidQueryShape, source.origin, "row source requires a table-valued function");
        else if (catalog && catalog->routineLookupComplete(names, name, false))
          c.report(DiagnosticCode::UnknownRoutine, source.origin, "row generator is absent from the catalog");
      }
    }
    output.columnAliases = qualified(c, table.columnAliases);
    if (!output.columnAliases.empty()) {
      if (definition.arityKnown && definition.columns.size() != output.columnAliases.size()) {
        if (view->syntax.kind == SparkGeneratorKind::Custom)
          c.report(DiagnosticCode::InvalidQueryShape, source.origin, "row generator output alias count does not match its function");
        definition.columns.clear();
        definition.complete = definition.arityKnown = false;
      }
      if (!definition.arityKnown) {
        definition.columns.resize(output.columnAliases.size());
        definition.complete = definition.arityKnown = true;
      }
      for (std::size_t column = 0; column < output.columnAliases.size(); ++column)
        definition.columns[column].name = output.columnAliases[column];
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.sparkGenerator = std::move(view);
  }

  void bindRedshiftSuperSource(ModelStatement &query, const Statement &statement, const TableSource &table,
                               ModelTable &output, ExprId input, std::size_t tableOffset,
                               const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.redshiftSuperSource;
    auto row = std::make_shared<ModelRedshiftSuperSource>();
    auto &syntax = row->syntax;
    syntax.kind = source.kind;
    syntax.input = input;
    syntax.withOffset = source.withOffset;
    syntax.origin = output.sourceNameOrigin = source.origin;
    syntax.valueName = identifier(c, *source.valueName);
    if (source.keyName) syntax.keyName = identifier(c, *source.keyName);
    else if (source.withOffset) syntax.keyName = "offset_col";
    const bool object = source.kind == RedshiftSuperSourceKind::ObjectUnpivot;
    row->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : row->argumentTables) index += tableOffset;
    bind(query, input, row->argumentTables, false, ctes, outer, pendingQueries,
         shapeForTables(query, row->argumentTables));
    validateRowSourceArgument(query, input, {}, "Redshift SUPER row source");
    const auto &argument = query.expressions.at(input);
    const auto argumentType = earlyRowSourceType(query, input);
    if (argument.kind == ExprKind::Star || argumentType.arrayDimensions ||
        (argumentType.flavor != "redshift-super" && argumentType.family != TypeFamily::Null &&
         (argumentType.family != TypeFamily::Unknown || !argumentType.opaqueName.empty())))
      c.report(DiagnosticCode::InvalidQueryShape, argument.origin, "Redshift SUPER row source requires a SUPER expression");

    std::vector<ExprId> work{input};
    std::unordered_set<ExprId> seen;
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      if (!seen.insert(id).second) continue;
      const auto &value = query.expressions.at(id);
      work.insert(work.end(), value.operands.begin(), value.operands.end());
      if (!value.binding) continue;
      const auto &binding = *value.binding;
      const ModelStatement *owner = binding.scope == query.id ? &query : nullptr;
      if (!owner)
        for (auto frame = outer.rbegin(); frame != outer.rend(); ++frame)
          if (frame->query->id == binding.scope) {
            owner = frame->query;
            break;
          }
      if (!owner || binding.table >= owner->tables.size()) continue;
      const auto &reference = owner->tables[binding.table];
      const auto *set = reference.query && reference.query <= c.model.queries.size()
          ? &c.model.at(reference.query - 1).setOperation : nullptr;
      if (reference.workingTableOf || (set && *set && (*set)->recursive))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Redshift cannot expand SUPER values produced by a recursive CTE");
      if (object && owner != &query && reference.redshiftSuperSource &&
          reference.redshiftSuperSource->syntax.kind == RedshiftSuperSourceKind::ObjectUnpivot)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Redshift object unpivot cannot reference an object-unpivot value from an outer query");
    }

    TableDefinition definition;
    definition.name = output.alias;
    const auto addColumn = [&](const std::string &name, SqlType type) {
      definition.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
    };
    auto superType = catalogTypeFromText(activeProfile(), "SUPER").value_or(SqlType{});
    superType.nullability = Nullability::Nullable;
    addColumn(*syntax.valueName, std::move(superType));
    if (syntax.keyName) {
      if (columnEquals(*syntax.keyName, *syntax.valueName))
        c.report(DiagnosticCode::DuplicateAlias, source.keyName ? source.keyName->range : source.origin,
                 "Redshift SUPER element and position names must differ");
      addColumn(*syntax.keyName, categoryType(object ? ValueType::String : ValueType::Integer, Nullability::NotNull));
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.redshiftSuperSource = std::move(row);
  }
  void bindGoogleSqlUnnest(ModelStatement &query, const Statement &statement, const TableSource &table,
                           ModelTable &output, ExprId argument, std::size_t tableOffset,
                           const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.googleSqlUnnest;
    auto unnest = std::make_shared<ModelGoogleSqlUnnest>();
    auto &syntax = unnest->syntax;
    syntax.expression = argument;
    syntax.withOffset = source.withOffset;
    syntax.implicit = source.implicit;
    syntax.origin = source.origin;
    if (source.offsetAlias) syntax.offsetAlias = identifier(c, *source.offsetAlias);
    unnest->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : unnest->argumentTables) index += tableOffset;
    bind(query, argument, unnest->argumentTables, false, ctes, outer, pendingQueries,
         shapeForTables(query, unnest->argumentTables));
    std::unordered_set<std::size_t> forbidden;
    if (table.lateralLeft && (table.join == JoinKind::Right || table.join == JoinKind::Full))
      for (const auto left : lateralInputs(statement, table.lateralLeft, query.tables.size() - tableOffset))
        forbidden.insert(left + tableOffset);
    validateRowSourceArgument(query, argument, forbidden);
    auto input = earlyRowSourceType(query, argument);
    TableDefinition definition;
    definition.name = output.alias;
    definition.complete = definition.arityKnown = input.arrayDimensions == 1 &&
        (input.family != TypeFamily::Unknown || input.structured || !input.opaqueName.empty());
    const auto addColumn = [&](std::string name, SqlType type, bool notNull = false) {
      if (definition.columns.size() >= c.options.limits.columnsPerQuery) limit("GoogleSQL UNNEST output column limit exceeded");
      definition.columns.push_back({std::move(name), valueCategory(type),
          std::make_shared<const SqlType>(std::move(type)), notNull});
    };
    if (input.arrayDimensions == 1) --input.arrayDimensions;
    else input = {};
    if (input.structured && input.structured->kind == StructuredTypeKind::Row) {
      unnest->structElement = true;
      for (std::size_t i = 0; i < input.structured->fields.size(); ++i)
        addColumn(input.structured->names[i], input.structured->fields[i]);
    } else {
      addColumn(output.alias, std::move(input));
    }
    if (syntax.withOffset) {
      const auto offset = syntax.offsetAlias.value_or("offset");
      if (!output.alias.empty() && columnEquals(offset, output.alias))
        c.report(DiagnosticCode::DuplicateAlias, source.offsetAlias ? source.offsetAlias->range : source.origin,
                 "UNNEST element and offset aliases must differ");
      unnest->offsetColumn = definition.columns.size();
      auto offsetType = categoryType(ValueType::Integer, Nullability::NotNull);
      offsetType.bits = 64;
      offsetType.unsignedInteger = false;
      addColumn(offset, std::move(offsetType), true);
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.googleSqlUnnest = std::move(unnest);
  }
  TableDefinition derbyTableFunctionOutput(ModelExpression &call) {
    TableDefinition result;
    result.name = call.name.back();
    call.routineKind = RoutineKind::TableFunction;
    if (call.name.size() == 2 && call.name.front() == "SYSCS_DIAG" && call.name.back() == "SPACE_TABLE") {
      static constexpr std::pair<const char *, const char *> columns[] = {
          {"CONGLOMERATENAME", "VARCHAR(128)"}, {"ISINDEX", "SMALLINT"}, {"NUMALLOCATEDPAGES", "BIGINT"},
          {"NUMFREEPAGES", "BIGINT"}, {"NUMUNFILLEDPAGES", "BIGINT"}, {"PAGESIZE", "INTEGER"},
          {"ESTIMSPACESAVING", "BIGINT"}, {"TABLEID", "CHAR(36)"},
      };
      if (call.operands.size() > 2)
        c.report(DiagnosticCode::RoutineArgumentCount, call.origin, "Derby SPACE_TABLE expects zero to two arguments");
      for (const auto &[column, spelling] : columns) {
        auto type = catalogTypeFromText(Dialect::Derby, spelling).value_or(SqlType{});
        const auto notNull = std::string_view(column) != "CONGLOMERATENAME";
        type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
        result.columns.push_back({column, valueCategory(type), std::make_shared<const SqlType>(std::move(type)), notNull});
      }
      return result;
    }
    if (catalog) {
      const auto signatures = catalog->findRoutines(names, call.name, false);
      const RoutineDefinition *match = nullptr;
      for (const auto &routine : signatures) {
        checkStop(c);
        if (routine.minArguments > call.operands.size() ||
            (!routine.variadic && call.operands.size() > routine.maxArguments)) continue;
        if (match) {
          match = nullptr;
          break;
        }
        match = &routine;
      }
      if (match && match->tableResult) return *match->tableResult;
      if (match && match->kind == RoutineKind::Scalar)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin, "Derby TABLE requires a table-valued function");
      else if (signatures.empty() && catalog->routineLookupComplete(names, call.name, false))
        c.report(DiagnosticCode::UnknownRoutine, call.origin, "Derby table function was not found in the current catalog");
    }
    result.complete = result.arityKnown = false;
    return result;
  }

  std::optional<TableDefinition> firebirdProcedureOutput(const std::vector<std::string> &name,
                                                         std::size_t arguments, SourceRange origin, bool explicitCall) {
    if (name.empty() || name.size() > 2) return {};
    const auto package = name.size() == 2 ? name.front() : std::string{};
    const auto declared = std::find_if(names.routines.rbegin(), names.routines.rend(), [&](const auto &routine) {
      return routine.procedure && routine.name == name.back() && routine.packageName == package;
    });
    const auto available = declared != names.routines.rend() || !catalog
        ? std::vector<RoutineDefinition>{} : catalog->findRoutines(names, name, true);
    const auto *signature = declared != names.routines.rend() ? &*declared :
        available.size() == 1 ? &available.front() : nullptr;
    if (!signature && !explicitCall) return {};
    if (signature) {
      if (signature->kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "Firebird FROM requires a selectable stored procedure with SUSPEND");
      else if (arguments < signature->minArguments || arguments > signature->maxArguments)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "argument count does not match the Firebird procedure signature");
      if (signature->tableResult) return *signature->tableResult;
    } else if (catalog && catalog->routineLookupComplete(names, name, true)) {
      c.report(DiagnosticCode::UnknownRoutine, origin, "Firebird procedure not found in the current catalog");
    }
    TableDefinition shape;
    shape.name = name.back();
    shape.complete = shape.arityKnown = false;
    return shape;
  }

  TableDefinition postgresFunctionOutput(const ModelSelect &query, const ModelTable &table,
                                         ModelPostgresTableFunction &function) {
    TableDefinition result;
    result.name = table.alias;
    for (const auto &member : function.members) {
      checkStop(c);
      const auto &call = query.expressions.at(member.call);
      if (call.kind == ExprKind::PostgresMultiUnnest) {
        for (const auto argument : call.operands) {
          const auto &array = query.expressions.at(argument);
          const auto simpleArray = [&] {
            if (array.castType) {
              const auto type = resolveDeclaredType(*array.castType, c.dialect).type;
              return type.arrayDimensions && type.opaqueName.empty() && type.family != TypeFamily::Unknown;
            }
            if (array.binding && array.binding->scope == query.id) {
              const auto &bound = query.tables.at(array.binding->table).definition;
              const auto type = bound ? bound->columns.at(array.binding->column).sqlType : nullptr;
              return type && type->arrayDimensions && type->opaqueName.empty() && type->family != TypeFamily::Unknown;
            }
            return array.kind == ExprKind::ArrayConstructor && !array.query &&
                std::all_of(array.operands.begin(), array.operands.end(), [&](ExprId item) {
                  const auto kind = query.expressions.at(item).kind;
                  return kind == ExprKind::Number || kind == ExprKind::String || kind == ExprKind::Boolean || kind == ExprKind::Null;
                });
          };
          // Composite arrays can expose more than one output field. Leave
          // arity unverified when the element domain is unavailable.
          if (!simpleArray()) result.complete = result.arityKnown = false;
          if (result.columns.size() >= c.options.limits.columnsPerQuery)
            limit("multiple-array UNNEST output column limit exceeded");
          function.arrayOutputArguments.emplace_back(result.columns.size(), argument);
          result.columns.push_back({"unnest", ValueType::Unknown});
        }
        continue;
      }
      const auto kind = callKind(call, c.dialect);
      if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window ||
          kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin,
                 "an aggregate, window function or procedure cannot be used as a FROM function");
      const auto count = call.operands.size();
      const auto named = namedActuals(query, call.operands);
      std::vector<RoutineDefinition> candidates;
      const auto *script = c.options.extension == SqlExtension::DuckDb
          ? dynamic_cast<const ScriptContext *>(catalog) : nullptr;
      const auto macro = script ? script->duckDbMacro(names, call.name, true) : nullptr;
      if (catalog)
        for (auto &candidate : catalog->findRoutines(names, call.name, false)) {
          checkStop(c);
          if (count >= candidate.minArguments && (candidate.variadic || count <= candidate.maxArguments) &&
              namedActualsMatch(candidate, named))
            candidates.push_back(std::move(candidate));
        }
      auto *shape = macro ? macro->tableResult.get() :
          candidates.size() == 1 ? candidates.front().tableResult.get() : nullptr;
      const auto builtin = call.routineResolved && call.routineSchema != "pg_catalog"
          ? std::optional<OperatorInfo>{}
          : builtinOperator(activeProfile(), call.name, call.nameQuoted, count);
      if (!shape && builtin && builtin->nativeTableResult &&
          call.routineResolved && call.routineSchema == "pg_catalog")
        shape = builtin->nativeTableResult(c.options);
      const bool knownScalar = !shape && ((builtin && builtin->kind == RoutineKind::Scalar) ||
          ((call.routineType || kind == RoutineKind::Scalar) &&
           (call.type != ValueType::Unknown || (call.routineType && call.routineType->family != TypeFamily::Unknown))));
      if (!member.columns.empty()) {
        if (shape || knownScalar)
          c.report(DiagnosticCode::InvalidQueryShape, member.columns.front().origin,
                   "a column definition list applies to a function returning anonymous record");
        std::set<std::string> fields;
        for (const auto &column : member.columns) {
          checkStop(c);
          if (!fields.insert(column.name).second)
            c.report(DiagnosticCode::DuplicateAlias, column.origin,
                     "duplicate function output column: " + column.name);
          auto type = resolveDeclaredType(column.type, c.dialect);
          if (!type.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, column.type.origin, type.error);
          result.columns.push_back({column.name, valueCategory(type.type),
                                     std::make_shared<const SqlType>(std::move(type.type))});
        }
      } else if (shape) {
        result.columns.insert(result.columns.end(), shape->columns.begin(), shape->columns.end());
        result.complete &= shape->complete;
        result.arityKnown &= shape->arityKnown;
      } else if (knownScalar || (builtin && builtin->kind == RoutineKind::TableFunction)) {
        const auto field = function.rowsFrom ? call.name.back() : table.alias;
        const auto type = call.type != ValueType::Unknown || !builtin ? call.type : builtin->fixedResult;
        result.columns.push_back({field, type, call.routineType});
      } else {
        result.complete = false;
        result.arityKnown = false;
      }
      if (result.columns.size() > c.options.limits.columnsPerQuery)
        limit("function output column limit exceeded");
    }
    if (function.withOrdinality) {
      auto type = categoryType(ValueType::Integer);
      type.bits = 64;
      type.nullability = Nullability::NotNull;
      result.columns.push_back({"ordinality", ValueType::Integer,
                                std::make_shared<const SqlType>(std::move(type)), true});
    }
    return result;
  }
  TableDefinition sqlServerFunctionOutput(const ModelSelect &m, const ModelTable &table,
                                          const ModelSqlServerTableFunction &function, SourceRange origin) {
    TableDefinition output;
    output.name = table.alias.empty() ? table.name.back() : table.alias;
    using Kind = SqlServerRowFunction;
    const auto count = function.arguments.size();
    if (function.kind == Kind::XmlNodes) {
      if (count != 1)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "the XML nodes method requires one XQuery argument");
      else {
        const auto &argument = m.expressions.at(function.arguments.front());
        if (argument.kind != ExprKind::String)
          c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                   "the XML nodes method's XQuery argument must be a string literal");
      }
      if (!m.context.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
        c.report(DiagnosticCode::InvalidQueryShape, origin, "the XML nodes method requires SET QUOTED_IDENTIFIER ON");
      const auto &receiver = m.expressions.at(function.xmlReceiver);
      auto type = c.model.types.get(receiver.sqlType);
      if (receiver.sqlServerScalar && m.context.sqlServerScalars &&
          *receiver.sqlServerScalar < m.context.sqlServerScalars->size()) {
        if (const auto &declared = m.context.sqlServerScalars->at(*receiver.sqlServerScalar).type) type = *declared;
      }
      if (receiver.localSymbol) {
        const auto local = std::find_if(m.context.localSymbols().begin(), m.context.localSymbols().end(),
            [&](const auto &symbol) { return symbol.symbol == receiver.localSymbol; });
        if (local != m.context.localSymbols().end() && local->sqlType) type = *local->sqlType;
      }
      const auto owner = sqlServerMethodOwner(type.opaqueName);
      if (owner != SqlServerMethodOwner::Xml) type = {};
      type.opaqueName = {"xml"};
      type.flavor = sqlServerXmlContextNode;
      type.nullability = Nullability::NotNull;
      output.columns.push_back({"node", ValueType::Unknown, std::make_shared<const SqlType>(std::move(type)), true});
      return output;
    }
    if (function.kind == Kind::UserDefined) {
      ModelExpression resolved;
      validateRoutine(table.name, count, false, origin, &resolved);
      if (resolved.routineResolved && resolved.routineKind != RoutineKind::Unknown &&
          resolved.routineKind != RoutineKind::TableFunction)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "FROM requires a table-valued function");
      if (catalog && resolved.routineKind == RoutineKind::TableFunction)
        for (const auto &routine : catalog->findRoutines(names, table.name, false))
          if (routine.tableResult && count >= routine.minArguments &&
              (routine.variadic || count <= routine.maxArguments))
            return *routine.tableResult;
      output.complete = false;
      output.arityKnown = false;
      return output;
    }
    if (function.fullText) {
      const auto &fts = *function.fullText;
      if (fts.relation.size() == 4 && !fts.relation.front().empty())
        c.report(DiagnosticCode::InvalidQueryShape, fts.relationOrigin,
                 "SQL Server full-text row sources cannot query a linked server");
      const auto source = sqlServerFullTextCatalogName(fts.relation, names);
      if (catalog && !source.empty()) {
        const auto definition = catalog->findTable(names, source);
        if (!definition && catalog->tableLookupComplete(names, source))
          c.report(DiagnosticCode::UnknownTable, fts.relationOrigin,
                   "full-text source table or view not found in the supplied catalog");
        if (definition && definition->complete)
          for (const auto &column : fts.columns) {
            checkStop(c);
            const auto field = std::find_if(definition->columns.begin(), definition->columns.end(),
                [&](const auto &candidate) { return columnEquals(candidate.name, column.name); });
            if (field == definition->columns.end())
              c.report(DiagnosticCode::UnknownColumn, column.origin,
                       "column not found on the full-text source: " + column.name);
            else if (!possibleSqlServerFullTextColumn(field->type, field->sqlType.get()))
              c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                       "column type is ineligible for a SQL Server full-text index");
          }
      }
      auto rank = categoryType(ValueType::Integer, Nullability::NotNull);
      rank.bits = 32;
      rank.unsignedInteger = false;
      output.columns.push_back({"KEY", ValueType::Unknown,
          std::make_shared<const SqlType>(categoryType(ValueType::Unknown, Nullability::NotNull)), true});
      output.columns.push_back({"RANK", ValueType::Integer,
          std::make_shared<const SqlType>(std::move(rank)), true});
      return output;
    }
    const bool openJson = function.kind == Kind::OpenJson;
    if (count < (openJson ? 1u : 2u) || count > (openJson ? 2u : 3u))
      c.report(DiagnosticCode::RoutineArgumentCount, origin,
               std::string(sqlServerRowFunctionName(function.kind)) + " called with the wrong number of arguments");
    const auto add = [&](std::string name, SqlType type) {
      const auto category = valueCategory(type);
      output.columns.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
    };
    const auto integer = [](int bits) {
      auto type = categoryType(ValueType::Integer);
      type.bits = bits;
      type.unsignedInteger = false;
      return type;
    };
    const auto signedLiteral = [&](const ModelExpression &argument) {
      const auto *literal = &argument;
      bool negative = false;
      while (literal->kind == ExprKind::Unary && literal->operands.size() == 1 &&
             (literal->value == "-" || literal->value == "+")) {
        checkStop(c);
        if (literal->value == "-") negative = !negative;
        literal = &m.expressions.at(literal->operands.front());
      }
      return std::make_pair(literal, negative);
    };
    const auto argumentType = [&](std::size_t index) -> SqlType {
      if (index >= count) return {};
      const auto &argument = m.expressions.at(function.arguments[index]);
      if (argument.castType)
        return resolveDeclaredType(*argument.castType, c.dialect, TypeUse::Cast).type;
      if (argument.binding && argument.binding->scope == m.id) {
        const auto &binding = *argument.binding;
        const auto &definition = m.tables.at(binding.table).definition;
        if (definition && definition->columns.at(binding.column).sqlType)
          return *definition->columns.at(binding.column).sqlType;
      }
      if (argument.sqlServerScalar && m.context.sqlServerScalars) {
        const auto &local = m.context.sqlServerScalars->at(*argument.sqlServerScalar);
        if (local.type) return *local.type;
      }
      if (argument.localSymbol)
        for (const auto &local : m.context.localSymbols())
          if (local.symbol == argument.localSymbol && local.sqlType) return *local.sqlType;
      const auto [literal, negative] = signedLiteral(argument);
      if (literal->kind == ExprKind::Number) return sqlServerNumericLiteral(literal->value, negative);
      auto type = categoryType(argument.type);
      if (argument.kind == ExprKind::String) type.nationalCharacter = argument.unicodeString;
      return type;
    };
    if (openJson && !function.columns.empty()) {
      std::set<std::string> namesSeen;
      for (const auto &column : function.columns) {
        checkStop(c);
        const auto resolved = resolveDeclaredType(column.type, c.dialect);
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, resolved.error);
        const auto name = asciiUpper(column.name);
        if (!namesSeen.insert(name).second)
          c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate OPENJSON output column: " + column.name);
        if (column.asJson &&
            (column.type.name.size() != 1 || asciiUpper(column.type.name.front()) != "NVARCHAR" ||
             column.type.arguments.size() != 1 || asciiUpper(column.type.arguments.front().value) != "MAX"))
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "OPENJSON AS JSON requires nvarchar(max)");
        add(column.name, resolved.type);
      }
    } else if (openJson) {
      SqlType text;
      text.family = TypeFamily::VarCharacter;
      text.nationalCharacter = true;
      text.lengthUnit = LengthUnit::Utf16CodeUnits;
      auto key = text;
      key.length = 4000;
      text.flavor = "max";
      text.collation = argumentType(0).collation;
      add("key", std::move(key));
      add("value", std::move(text));
      add("type", integer(32));
    } else if (function.kind == Kind::StringSplit) {
      auto value = argumentType(0);
      const auto separator = argumentType(1);
      if (separator.nationalCharacter.value_or(false)) value.nationalCharacter = true;
      value.family = TypeFamily::VarCharacter;
      if (value.nationalCharacter)
        value.lengthUnit = *value.nationalCharacter ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
      add("value", std::move(value));
      if (count == 3) {
        const auto &ordinal = m.expressions.at(function.arguments[2]);
        const auto [literal, negative] = signedLiteral(ordinal);
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto nonzero = spelling.find_first_not_of('0');
          if (nonzero != std::string_view::npos) {
            if (!negative && spelling.substr(nonzero) == "1") {
              add("ordinal", integer(64));
            } else {
              c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin,
                       "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
            }
          }
        } else if (ordinal.kind != ExprKind::Null) {
          if (literal->kind == ExprKind::Name || literal->kind == ExprKind::Parameter || literal->kind == ExprKind::String)
            c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin, "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
          output.complete = false;
          output.arityKnown = false;
        }
      }
    } else {
      SqlType outputType;
      int decimalWhole = 0, decimalScale = 0;
      bool decimalShapeKnown = true, allNull = count != 0;
      std::string decimalSpelling;
      for (std::size_t index = 0; index < count; ++index) {
        checkStop(c);
        const auto &argument = m.expressions.at(function.arguments[index]);
        const auto type = argumentType(index);
        allNull &= type.family == TypeFamily::Null;
        if (!type.opaqueName.empty() || type.family == TypeFamily::Unknown || type.family == TypeFamily::Numeric ||
            type.family == TypeFamily::Null) continue;
        const auto error = [&](const char *message) { c.report(DiagnosticCode::InvalidQueryShape, argument.origin, message); };
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Decimal) ||
            type.bits == 1) {
          error("GENERATE_SERIES expects tinyint, smallint, int, bigint, decimal or numeric arguments");
          continue;
        }
        if (outputType.family == TypeFamily::Unknown ||
            (outputType.family == TypeFamily::Integer && !outputType.bits && type.family == TypeFamily::Integer))
          outputType = type;
        if (outputType.family != type.family || (type.family == TypeFamily::Integer && outputType.bits &&
            type.bits && outputType.bits != type.bits)) {
          error("GENERATE_SERIES arguments must use the same SQL Server numeric type");
          continue;
        }
        if (type.family != TypeFamily::Decimal) continue;
        const auto written = argument.castType && argument.castType->name.size() == 1
            ? asciiUpper(argument.castType->name.front()) : std::string{};
        const auto literal = signedLiteral(argument).first->kind == ExprKind::Number;
        const auto spelling = written == "DECIMAL" || written == "DEC" ? "DECIMAL" :
            written == "NUMERIC" || literal ? "NUMERIC" : "";
        if (*spelling) {
          if (!decimalSpelling.empty() && decimalSpelling != spelling)
            error("GENERATE_SERIES requires matching DECIMAL or NUMERIC argument types");
          decimalSpelling = spelling;
        }
        if (!type.precision || !type.scale) decimalShapeKnown = false;
        else {
          decimalWhole = std::max(decimalWhole, *type.precision - *type.scale);
          decimalScale = std::max(decimalScale, *type.scale);
        }
      }
      if (allNull) outputType = integer(32);
      if (outputType.family == TypeFamily::Decimal) {
        if (decimalWhole + decimalScale > 38)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "GENERATE_SERIES combined decimal precision exceeds 38 digits");
        outputType.precision = decimalShapeKnown ? std::optional<int>{std::max(1, decimalWhole + decimalScale)} : std::nullopt;
        outputType.scale = decimalShapeKnown ? std::optional<int>{decimalScale} : std::nullopt;
      }
      outputType.nullability = Nullability::Unknown;
      add("value", std::move(outputType));
      if (count == 3) {
        const auto &step = m.expressions.at(function.arguments[2]);
        const auto *literal = signedLiteral(step).first;
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto mantissa = spelling.substr(0, spelling.find_first_of("eE"));
          if (mantissa.find_first_not_of("0.") == std::string_view::npos)
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "GENERATE_SERIES step must be nonzero");
        }
      }
    }
    return output;
  }
  void validateDistribution(const ModelDdl &ddl, StatementKind statement) {
    using Option = DistributionOptionKind;
    using Clustering = PrimaryKeyClustering;
    const auto error = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    std::set<Option> seen;
    std::optional<std::uint64_t> shards;
    const DistributionOption *preSplit = nullptr;
    for (const auto &option : ddl.distribution) {
      if (!seen.insert(option.kind).second)
        error(option.origin, "duplicate " + std::string(distributionOptionName(option.kind)));
      if (option.kind == Option::ShardRowIdBits) {
        shards = std::get<std::uint64_t>(option.value);
        if (*shards > 15) error(option.origin, "SHARD_ROW_ID_BITS must be between 0 and 15");
      } else if (option.kind == Option::PreSplitRegions) {
        preSplit = &option;
        if (std::get<std::uint64_t>(option.value) > 15)
          error(option.origin, "PRE_SPLIT_REGIONS must be between 0 and 15");
      } else if (option.kind == Option::Sharding) {
        const auto &mode = std::get<std::string>(option.value);
        if (std::find(oceanBaseTableGroupShardingModes.begin(), oceanBaseTableGroupShardingModes.end(), mode) ==
            oceanBaseTableGroupShardingModes.end())
          error(option.origin, "SHARDING must be NONE, PARTITION, or ADAPTIVE");
      }
    }
    if (c.dialect != Dialect::TiDB || ddl.object != ObjectKind::Table) return;

    const BasicConstraint<std::string, std::vector<std::string>> *primary = nullptr;
    const auto findPrimary = [&](const auto &constraint) {
      if (constraint.kind == ConstraintKind::PrimaryKey && !primary) primary = &constraint;
    };
    for (const auto &constraint : ddl.constraints) findPrimary(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) findPrimary(constraint);

    const bool creating = statement == StatementKind::Create;
    std::optional<std::uint64_t> randomShards;
    const auto checkColumn = [&](const auto &column) {
      if (!column.autoRandom) return;
      const auto &random = *column.autoRandom;
      const auto shardBits = random.shardBits.value_or(5);
      const auto rangeBits = random.rangeBits.value_or(64);
      if (randomShards) error(random.origin, "only one column may use AUTO_RANDOM");
      randomShards = shardBits;
      if (shardBits < 1 || shardBits > 15)
        error(random.origin, "AUTO_RANDOM shard bits must be between 1 and 15");
      if (rangeBits < 32 || rangeBits > 64)
        error(random.origin, "AUTO_RANDOM range bits must be between 32 and 64");
      if (!column.type.name.empty() &&
          (column.type.name.size() != 1 ||
           (asciiUpper(column.type.name.front()) != "BIGINT" && asciiUpper(column.type.name.front()) != "INT8")))
        error(random.origin, "AUTO_RANDOM requires a BIGINT column");
      const auto unsignedType = std::any_of(column.type.modifiers.begin(), column.type.modifiers.end(),
          [](const auto &word) { return asciiUpper(word) == "UNSIGNED" || asciiUpper(word) == "ZEROFILL"; });
      if (rangeBits <= 64 && shardBits <= 15 && rangeBits < shardBits + (unsignedType ? 27 : 28))
        error(random.origin, "AUTO_RANDOM must leave at least 27 auto-increment bits");
      if (column.defaultValue || column.generated || column.identity != IdentityKind::None)
        error(random.origin, "AUTO_RANDOM conflicts with DEFAULT, GENERATED or AUTO_INCREMENT");
      if (creating && (!primary || primary->columns.empty() ||
          !columnEquals(primary->columns.front(), column.name) ||
          primary->clustering == Clustering::Nonclustered))
        error(random.origin, "AUTO_RANDOM requires the first column of a clustered PRIMARY KEY");
    };
    for (const auto &column : ddl.definitions) checkColumn(column);
    for (const auto &action : ddl.actions)
      if (action.column) checkColumn(*action.column);

    if (shards.value_or(0) &&
        (randomShards || (primary && primary->clustering == Clustering::Clustered))) {
      const auto option = std::find_if(ddl.distribution.begin(), ddl.distribution.end(),
          [](const auto &value) { return value.kind == Option::ShardRowIdBits; });
      error(option->origin, "SHARD_ROW_ID_BITS requires an implicit row ID");
    }
    const auto splitBits = randomShards ? randomShards : shards;
    if (preSplit && splitBits && std::get<std::uint64_t>(preSplit->value) > *splitBits)
      error(preSplit->origin, "PRE_SPLIT_REGIONS exceeds the configured shard bits");
  }
  void applyRowMatch(const RowMatchSyntax &syntax,ModelTable &table) {
    ModelRowMatch match;
    if (syntax.partition) match.partition=identifier(c,*syntax.partition);
    match.order=identifier(c,syntax.order);
    match.measure=identifier(c,syntax.measure);
    match.variable=identifier(c,syntax.variable);
    match.testColumn=identifier(c,syntax.testColumn);
    match.comparison=syntax.comparison;
    match.threshold=syntax.threshold;
    match.descending=syntax.descending;
    match.nullOrdering=syntax.nullOrdering;
    match.origin=syntax.origin;
    const auto input=table.definition;
    const auto field=[&](std::string_view name,SourceRange range)->const ColumnDefinition * {
      if (!input || !input->complete || !input->arityKnown) return nullptr;
      const auto found=std::find_if(input->columns.begin(),input->columns.end(),[&](const auto &value) {
        return columnEquals(value.name,name);
      });
      if (found!=input->columns.end()) return &*found;
      c.report(DiagnosticCode::UnknownColumn,range,"row pattern input column not found: "+std::string(name));
      return nullptr;
    };
    field(match.order,syntax.order.range);
    if (const auto *test=field(match.testColumn,syntax.testColumn.range);test && test->sqlType) {
      const auto family=test->sqlType->family;
      if (test->sqlType->arrayDimensions || (family!=TypeFamily::Integer &&
          family!=TypeFamily::Decimal && family!=TypeFamily::Numeric))
        c.report(DiagnosticCode::InvalidQueryShape,syntax.testColumn.range,
                 "row pattern comparison needs a numeric input column");
    }
    TableDefinition output;
    output.name=table.alias.empty()?table.name.back():table.alias;
    output.kind=ObjectKind::View;
    if (match.partition) {
      const auto *column=field(*match.partition,syntax.partition->range);
      output.columns.push_back(column?*column:ColumnDefinition{*match.partition});
      if (columnEquals(*match.partition,match.measure))
        c.report(DiagnosticCode::DuplicateAlias,syntax.measure.range,
                 "row pattern measure duplicates the partition column");
    }
    const auto type=std::make_shared<const SqlType>(resolveAggregateType(c.dialect,"COUNT",{}).type);
    output.columns.push_back({match.measure,valueCategory(*type),type,true});
    chargeColumns(output.columns.size());
    table.matchInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.rowMatch=std::move(match);
  }
  void applyPivot(const PivotSyntax &syntax, const std::unordered_map<ExprId, ExprId> &ids,
                  const ModelSelect &query, ModelTable &table) {
    auto pivot = std::make_shared<ModelPivot>();
    pivot->aggregate = syntax.aggregate;
    pivot->argument = qualified(c, syntax.argument);
    pivot->axes = qualified(c, syntax.axes);
    pivot->origin = syntax.origin;
    pivot->argumentOrigin = syntax.argumentOrigin;
    pivot->axisOrigin = syntax.axisOrigin;
    if (syntax.aggregateAlias) pivot->aggregateAlias = identifier(c, *syntax.aggregateAlias);
    if (syntax.inputAlias) pivot->inputAlias = identifier(c, *syntax.inputAlias);
    if (syntax.relationAlias) pivot->relationAlias = identifier(c, *syntax.relationAlias);
    const auto input = table.definition;
    const bool known = input && input->complete && input->arityKnown;
    const auto sourceColumn = [&](const auto &name, SourceRange range) -> std::optional<std::size_t> {
      if (name.empty()) return {};
      if (name.size() > 1) {
        const std::vector<std::string> prefix(name.begin(), name.end() - 1);
        const bool matches = pivot->inputAlias
            ? prefix.size() == 1 && relationEquals(prefix.front(), *pivot->inputAlias)
            : (prefix.size() == 1 && !table.name.empty() && relationEquals(prefix.front(), table.name.back())) ||
              (prefix.size() == table.name.size() && std::equal(prefix.begin(), prefix.end(), table.name.begin(),
                   [&](const auto &a, const auto &b) { return relationEquals(a, b); }));
        if (!matches) {
          c.report(DiagnosticCode::UnknownColumn, range, "PIVOT column is outside the input relation");
          return {};
        }
      }
      if (!known) return {};
      std::optional<std::size_t> found;
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        if (!columnEquals(name.back(), input->columns[i].name)) continue;
        if (found) {
          c.report(DiagnosticCode::AmbiguousColumn, range, "ambiguous PIVOT input column: " + name.back());
          return {};
        }
        found = i;
      }
      if (!found) c.report(DiagnosticCode::UnknownColumn, range, "PIVOT input column not found: " + name.back());
      return found;
    };
    std::set<std::size_t> consumed;
    for (std::size_t i=0;i<pivot->axes.size();++i) {
      checkStop(c);
      const auto axis=sourceColumn(std::vector<std::string>{pivot->axes[i]},syntax.axes[i].range);
      if (!axis) continue;
      if (!consumed.insert(*axis).second)
        c.report(DiagnosticCode::DuplicateAlias,syntax.axes[i].range,"PIVOT axis column is repeated");
      pivot->axisOrdinals.push_back(*axis);
    }
    pivot->argumentOrdinal = sourceColumn(pivot->argument, pivot->argumentOrigin);
    if (pivot->argumentOrdinal) consumed.insert(*pivot->argumentOrdinal);
    TableDefinition output;
    output.name = pivot->relationAlias.value_or(table.name.empty() ? std::string{} : table.name.back());
    output.kind = ObjectKind::View;
    output.complete = !pivot->axes.empty() && pivot->axisOrdinals.size()==pivot->axes.size() &&
        (pivot->argument.empty() || pivot->argumentOrdinal);
    output.arityKnown = output.complete;
    if (output.complete) {
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        pivot->groupingOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    SqlType measured;
    if (pivot->argumentOrdinal) {
      const auto &column = input->columns[*pivot->argumentOrdinal];
      measured = column.sqlType ? *column.sqlType : categoryType(column.type);
    }
    auto type = resolveAggregateType(c.dialect, pivot->aggregate, measured);
    if (!type.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, pivot->argumentOrigin, type.error);
    auto result = std::make_shared<const SqlType>(std::move(type.type));
    const auto literalHeading=[&](const auto &constant)->std::string {
      if (constant.kind==ExprKind::String && !constant.unicodeString &&
          constant.value.find('\'')==std::string::npos)
        return "'"+constant.value+"'";
      if (c.dialect!=Dialect::PostgreSQL) return {};
      if (constant.kind==ExprKind::Number) return constant.value;
      if (constant.kind==ExprKind::Null) return "NULL";
      if (constant.kind==ExprKind::Unary && constant.operands.size()==1 &&
          (constant.value=="+" || constant.value=="-")) {
        const auto &number=query.expressions.at(constant.operands.front());
        if (number.kind==ExprKind::Number) return constant.value+number.value;
      }
      return {};
    };
    for (const auto &bucket : syntax.buckets) {
      checkStop(c);
      BasicPivotBucket<std::string> lowered;
      if (bucket.name) lowered.name = identifier(c, *bucket.name);
      for (auto id:bucket.values) lowered.values.push_back(ids.at(id));
      lowered.origin = bucket.origin;
      if (c.dialect!=Dialect::SQLServer && lowered.values.size()!=pivot->axes.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,bucket.origin,"PIVOT bucket width must equal the axis width");
        output.complete=false;
      }
      std::string heading;
      if (lowered.name) heading = *lowered.name;
      else {
        for (auto id:lowered.values) {
          const auto value=literalHeading(query.expressions.at(id));
          if (value.empty()) { heading.clear(); break; }
          if (!heading.empty()) heading+='_';
          heading+=value;
        }
      }
      if (heading.empty()) output.complete = false;
      if (pivot->aggregateAlias && !heading.empty()) heading += "_" + *pivot->aggregateAlias;
      if (!heading.empty() && std::any_of(output.columns.begin(), output.columns.end(), [&](const auto &col) {
            return columnEquals(col.name, heading);
          })) c.report(DiagnosticCode::DuplicateAlias, bucket.origin, "PIVOT produces a duplicate output column: " + heading);
      output.columns.push_back({std::move(heading), valueCategory(*result), result,
          c.dialect==Dialect::PostgreSQL && pivot->aggregate=="COUNT"});
      pivot->buckets.push_back(std::move(lowered));
    }
    if (output.columns.size() > c.options.limits.columnsPerQuery)
      limit("PIVOT output column limit exceeded");
    chargeColumns(output.columns.size());
    table.pivotInput=input;
    table.definition = std::make_shared<const TableDefinition>(std::move(output));
    table.alias = pivot->relationAlias.value_or(std::string{});
    table.pivot = std::move(pivot);
  }
  void applyUnpivot(const UnpivotSyntax &syntax,const std::unordered_map<ExprId,ExprId> &ids,
                    const ModelSelect &query,ModelTable &table) {
    auto unpivot=std::make_shared<ModelUnpivot>();
    unpivot->origin=syntax.origin;
    const auto lowerNames=[&](const auto &names) {
      std::vector<std::string> result;
      for (const auto &name:names) result.push_back(identifier(c,name));
      return result;
    };
    unpivot->measures=lowerNames(syntax.measures);
    unpivot->descriptors=lowerNames(syntax.descriptors);
    unpivot->includeNulls=syntax.includeNulls;
    if (syntax.inputAlias) unpivot->inputAlias=identifier(c,*syntax.inputAlias);
    if (syntax.relationAlias) unpivot->relationAlias=identifier(c,*syntax.relationAlias);
    const auto input=table.definition;
    const bool known=input && input->complete && input->arityKnown;
    const bool oracle=c.dialect==Dialect::Oracle;
    const bool postgres=c.dialect==Dialect::PostgreSQL;
    std::set<std::size_t> consumed;
    std::vector<ValueType> categories(syntax.measures.size(),ValueType::Unknown);
    std::vector<bool> descriptorNotNull(syntax.descriptors.size(),true);
    std::map<std::string,std::pair<std::optional<std::size_t>,bool>> bindings;
    for (const auto &item:syntax.inputs) {
      checkStop(c);
      ModelUnpivot::Input lowered;
      lowered.origin=item.origin;
      lowered.columns=lowerNames(item.columns);
      for (auto label:item.labels) lowered.labels.push_back(ids.at(label));
      unpivot->inputs.push_back(std::move(lowered));
      if (item.columns.size()!=syntax.measures.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT input tuple width must match the measure list");
        continue;
      }
      if (!item.labels.empty() && item.labels.size()!=syntax.descriptors.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT label tuple width must match the descriptor list");
        continue;
      }
      for (std::size_t i=0;i<item.labels.size();++i) {
        const auto &label=query.expressions.at(ids.at(item.labels[i]));
        if (label.kind==ExprKind::Null || (oracle && label.kind==ExprKind::String && label.value.empty()))
          descriptorNotNull[i]=false;
      }
      if (!known) continue;
      std::vector<std::size_t> ordinals;
      for (std::size_t j=0;j<item.columns.size();++j) {
        const auto &name=unpivot->inputs.back().columns[j];
        auto [binding,first]=bindings.try_emplace(name);
        auto &[ordinal,ambiguous]=binding->second;
        if (first)
          for (std::size_t i=0;i<input->columns.size();++i) {
            if ((i&63u)==0) checkStop(c);
            if (!columnEquals(name,input->columns[i].name)) continue;
            if (ordinal) { ambiguous=true; break; }
            ordinal=i;
          }
        if (!ordinal || ambiguous) {
          c.report(ambiguous?DiagnosticCode::AmbiguousColumn:DiagnosticCode::UnknownColumn,item.columns[j].range,
                   ambiguous?"ambiguous UNPIVOT input column: "+name:"UNPIVOT input column not found: "+name);
          continue;
        }
        consumed.insert(*ordinal);
        ordinals.push_back(*ordinal);
        const auto type=input->columns[*ordinal].type;
        if (type==ValueType::Unknown || type==ValueType::Null) continue;
        auto &category=categories[j];
        if (category==ValueType::Unknown) category=type;
        else if (category!=type) {
          const auto numeric=[](ValueType kind) { return kind==ValueType::Integer || kind==ValueType::Decimal; };
          if ((oracle || postgres) && numeric(category) && numeric(type)) category=ValueType::Decimal;
          else c.report(DiagnosticCode::InvalidQueryShape,item.columns[j].range,
                        "UNPIVOT input columns for one measure have incompatible types");
        }
      }
      if (ordinals.size()==item.columns.size()) unpivot->inputOrdinals.push_back(std::move(ordinals));
    }
    TableDefinition output;
    output.name=unpivot->relationAlias.value_or(table.name.empty()?std::string{}:table.name.back());
    output.kind=ObjectKind::View;
    output.complete=known && unpivot->inputOrdinals.size()==syntax.inputs.size();
    output.arityKnown=output.complete;
    if (output.complete) {
      for (std::size_t i=0;i<input->columns.size();++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        unpivot->retainedOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    const auto add=[&](const std::string &name,SourceRange origin,SqlType type,bool nonNull) {
      if (std::any_of(output.columns.begin(),output.columns.end(),[&](const auto &field) {
            return columnEquals(field.name,name);
          }))
        c.report(DiagnosticCode::DuplicateAlias,origin,"UNPIVOT output column conflicts with another column: "+name);
      type.nullability=nonNull?Nullability::NotNull:Nullability::Nullable;
      const auto category=valueCategory(type);
      output.columns.push_back({name,category,std::make_shared<const SqlType>(std::move(type)),nonNull});
    };
    auto textLabel=catalogTypeFromText(c.dialect,postgres?"TEXT":oracle?"VARCHAR2(128)":"NVARCHAR(128)").value_or(SqlType{});
    if (oracle) textLabel.length.reset();
    for (std::size_t i=0;i<syntax.descriptors.size();++i)
      add(unpivot->descriptors[i],syntax.descriptors[i].range,oracle?SqlType{}:textLabel,descriptorNotNull[i]);
    const bool measureNotNull=syntax.measures.size()==1 && !unpivot->includeNulls.value_or(false);
    for (std::size_t i=0;i<syntax.measures.size();++i)
      add(unpivot->measures[i],syntax.measures[i].range,categoryType(categories[i]),measureNotNull);
    chargeColumns(output.columns.size());
    table.unpivotInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.alias=unpivot->relationAlias.value_or(std::string{});
    table.unpivot=std::move(unpivot);
  }
  std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>>
  postgresJsonTableColumns(const std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> &syntax,
                           const std::unordered_map<ExprId, ExprId> &ids, TableDefinition &output,
                           std::set<std::string> &seen, bool nested) {
    using Kind = JsonTableColumnKind;
    const auto registerName = [&](const NamePart &part) {
      auto name = identifier(c, part);
      if (!seen.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, part.range, "duplicate JSON_TABLE column or path name: " + name);
      return name;
    };
    std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> result;
    bool seenOrdinality = false;
    for (const auto &source : syntax) {
      checkStop(c);
      auto &column = result.emplace_back();
      column.kind = source.kind;
      column.path = source.path;
      column.origin = source.origin;
      column.format = source.format;
      column.wrapper = source.wrapper;
      column.quotes = source.quotes;
      column.onEmpty = source.onEmpty;
      column.onError = source.onError;
      column.onEmpty.fallback = ids.at(source.onEmpty.fallback);
      column.onError.fallback = ids.at(source.onError.fallback);
      if (source.kind == Kind::Nested) {
        if (source.pathName) column.pathName = registerName(*source.pathName);
        continue;
      }
      chargeColumns(1);
      column.name = registerName(*source.name);
      const bool ordinality = source.kind == Kind::Ordinality;
      SqlType type;
      if (ordinality) {
        if (seenOrdinality)
          c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                   "only one FOR ORDINALITY column is allowed in the same COLUMNS list");
        seenOrdinality = true;
        type = categoryType(ValueType::Integer);
        type.bits = 32;
        type.unsignedInteger = false;
      } else {
        column.type = lowerTypeSpec(c, source.type);
        const auto declared = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
        if (declared.error.empty()) type = declared.type;
        else c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, declared.error);
      }
      const bool notNull = ordinality && !nested;
      type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
      output.columns.push_back({*column.name, valueCategory(type),
                                std::make_shared<const SqlType>(std::move(type)), notNull});
    }
    // PostgreSQL exposes a path's own columns before the sibling child paths,
    // even when a NESTED declaration precedes a regular column in the source.
    for (std::size_t i = 0; i < syntax.size(); ++i)
      if (syntax[i].kind == Kind::Nested)
        result[i].children = postgresJsonTableColumns(syntax[i].children, ids, output, seen, true);
    return result;
  }

  std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>>
  jsonTableColumns(const std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> &syntax,
                   TableDefinition &output, std::set<std::string> &seen, bool complemented) {
    std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> result;
    for (const auto &source : syntax) {
      checkStop(c);
      BasicJsonTableColumn<std::string, std::vector<std::string>> column;
      column.kind = source.kind;
      column.path = source.path;
      column.origin = source.origin;
      column.onEmpty = source.onEmpty;
      column.onError = source.onError;
      if (source.kind == JsonTableColumnKind::Nested) {
        column.children = jsonTableColumns(source.children, output, seen, true);
      } else {
        chargeColumns(1);
        column.name = identifier(c, *source.name);
        if (!seen.insert(asciiUpper(*column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, source.name->range,
                   "duplicate JSON_TABLE output column: " + *column.name);
        ColumnDefinition field;
        field.name = *column.name;
        if (source.kind == JsonTableColumnKind::Ordinality) {
          field.type = ValueType::Integer;
          SqlType type;
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = true;
          field.sqlType = std::make_shared<const SqlType>(std::move(type));
          field.nonNullKnown = !complemented;
        } else {
          column.type = lowerTypeSpec(c, source.type);
          const auto resolved = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, resolved.error);
          field.type = typeCategory(column.type.name, c.dialect);
          field.sqlType = std::make_shared<const SqlType>(resolved.type);
        }
        output.columns.push_back(std::move(field));
      }
      result.push_back(std::move(column));
    }
    return result;
  }
  void finishValuesOutput(ModelSelect &q) {
    auto output = *q.tables.front().definition;
    auto &columns = output.columns;
    for (auto &column : columns) column.type = ValueType::Null;
    for (const auto &row : q.rows) {
      checkStop(c);
      if (row.size() != columns.size()) {
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions[row.front()].origin,
                 "VALUES rows have different numbers of columns");
        continue;
      }
      for (std::size_t i = 0; i < row.size(); ++i) {
        const auto cell = q.expressions[row[i]].type;
        auto &column = columns[i].type;
        if (c.dialect == Dialect::Trino) {
          auto &fact = columns[i].sqlType;
          if (&row == &q.rows.front()) {
            auto type = earlyRowSourceType(q, row[i]);
            if (type.arrayDimensions || type.structured) fact = std::make_shared<const SqlType>(std::move(type));
          } else if (fact && cell != ValueType::Null && *fact != earlyRowSourceType(q, row[i])) {
            fact.reset();
          }
        }
        if (column == ValueType::Null) column = cell;
        else if (cell != ValueType::Null && column != cell) {
          const bool numbers = (column == ValueType::Integer && cell == ValueType::Decimal) ||
                               (column == ValueType::Decimal && cell == ValueType::Integer);
          column = numbers ? ValueType::Decimal : ValueType::Unknown;
        }
      }
    }
    for (std::size_t i = 0; i < columns.size(); ++i)
      q.expressions[q.projections[i].expression].type = columns[i].type;
    q.tables.front().definition = std::make_shared<const TableDefinition>(std::move(output));
  }
  void assignCteColumns(TableDefinition &definition, const std::vector<std::string> &names,
                        SourceRange origin) {
    if (c.dialect == Dialect::PostgreSQL) {
      if (!definition.arityKnown || names.size() <= definition.columns.size())
        applyDerivedColumnAliases(definition, names, origin);
      return;
    }
    definition.columns.resize(names.size());
    for (std::size_t i = 0; i < names.size(); ++i)
      definition.columns[i].name = names[i];
    definition.complete = true;
    definition.arityKnown = true;
  }
  void deduplicateDuckDbColumns(TableDefinition &definition) {
    if (c.options.extension != SqlExtension::DuckDb) return;
    std::map<std::string, std::size_t> used;
    for (auto &column : definition.columns) {
      checkStop(c);
      if (column.name.empty()) continue;
      const auto key = asciiUpper(column.name);
      auto [entry, inserted] = used.try_emplace(key, 1);
      if (inserted) continue;
      for (;;) {
        checkStop(c);
        auto candidate = column.name + "_" + std::to_string(entry->second++);
        if (!used.try_emplace(asciiUpper(candidate), 1).second) continue;
        column.name = std::move(candidate);
        break;
      }
    }
  }
  void applyDerivedColumnAliases(TableDefinition &definition, const std::vector<std::string> &aliases,
                                 SourceRange origin) {
    const bool exact = c.dialect != Dialect::PostgreSQL;
    if (definition.arityKnown && (aliases.size() > definition.columns.size() ||
                                 (exact && aliases.size() != definition.columns.size()))) {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "derived column alias count does not match the query output");
      return;
    }
    if (!definition.arityKnown) {
      // An unresolved wildcard can shift all later expressions. Do not
      // attach their inferred types to the declared names by position.
      definition.columns.assign(aliases.size(), ColumnDefinition{});
      definition.arityKnown = exact;
    }
    for (std::size_t i = 0; i < aliases.size(); ++i)
      definition.columns[i].name = aliases[i];
    definition.complete = definition.arityKnown &&
        std::all_of(definition.columns.begin(), definition.columns.end(),
                    [](const auto &column) { return !column.name.empty(); });
    if (exact && c.dialect != Dialect::Trino) {
      std::set<std::string> names;
      for (const auto &alias : aliases)
        if (!names.insert(c.dialect == Dialect::MySQL ? asciiUpper(alias) : alias).second) {
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate derived column alias: " + alias);
          break;
        }
    }
  }
  void applySqliteBooleanOutputNames(TableDefinition &definition) const {
    if (c.dialect != Dialect::SQLite) return;
    bool adjusted = false;
    for (std::size_t i = 0; i < definition.columns.size(); ++i) {
      auto &name = definition.columns[i].name;
      const auto word = asciiUpper(name);
      if (word != "TRUE" && word != "FALSE") continue;
      adjusted = true;
      if (definition.arityKnown) name = "column" + std::to_string(i + 1);
      else name.clear();
    }
    if (!adjusted) return;
    // The engine disambiguates duplicate output names with additional suffixes.
    // Preserve incomplete shape when such suffixes would need to be inferred.
    std::set<std::string> names;
    for (const auto &column : definition.columns)
      if (column.name.empty() || !names.insert(asciiUpper(column.name)).second) {
        definition.complete = false;
        break;
      }
  }
  bool validateRecursiveMember(const Statement &syntax, const ModelSelect &member,
                               QueryId owner) {
    const auto references = std::count_if(member.tables.begin(), member.tables.end(),
        [&](const auto &table) { return table.workingTableOf == owner; });
    if (!references) return false;
    const auto features = inspectQueryFeatures(member, c.dialect, c.options.limits.nodes,
                                               c.options.shouldStop);
    if (!features) limit("recursive member feature inspection limit exceeded");
    const bool outerJoin = std::any_of(member.relations.begin(), member.relations.end(),
        [](const auto &r) { return r.join == JoinKind::Left || r.join == JoinKind::Right ||
                                   r.join == JoinKind::Full; });
    const auto recursiveLimit = featureStatus(c.dialect, c.options, SqlFeature::BoundedRecursiveUnion);
    const bool cappedUnion = syntax.limit.count || syntax.limit.offset;
    if (references != 1 || member.distinct || member.having ||
        !member.groupBy.empty() || member.groupByAll || features->aggregate || features->window ||
        outerJoin || !member.orderBy.empty() || member.limit || member.offset ||
        !syntax.orderBy.empty() || (cappedUnion && recursiveLimit == FeatureStatus::Unavailable))
      c.report(DiagnosticCode::UnsupportedSyntax, member.origin,
               "recursive member requires one direct work-table input and no aggregation, window, outer join, ordering or member pagination");
    if (cappedUnion && recursiveLimit == FeatureStatus::RequiresNewerVersion)
      c.report(DiagnosticCode::UnsupportedVersion, syntax.range, "recursive CTE LIMIT requires MySQL 8.0.19 or later");
    return true;
  }
  DialectProfile activeProfile() const { return {c.dialect, c.options.extension}; }

  Compilation &c;
  std::size_t loweringDepth = 0, cteDependencyVisits = 0;
  const CatalogSnapshot *catalog;
  NameResolutionContext names;
  std::optional<LocalBindingIndex> localBindings;
  std::vector<std::string> fabricCteDefinitions;
  const bool foldCteCase;
  std::vector<QueryId> &bindingOrder;
  std::unordered_set<std::string> scalarDeclarationNames;
  std::unordered_set<std::string> mysqlWrittenNames;
  std::vector<MySqlExpressionWrite> mysqlExpressionWrites;
  std::size_t inferredColumns = 0, duckDbGeneratedNameBytes = 0;
  std::size_t duckDbColumnEvaluationBudget = 100000;
  std::unordered_map<QueryId, std::shared_ptr<const Shape>> queryShapes;
  std::unordered_map<QueryId, std::map<std::string_view, std::size_t, std::less<>>> couchbaseLocalNames;
  const ExternalSymbol *localBinding(const std::vector<std::string> &name, bool record = false) {
    if (names.localScope) return names.localScope->find(name, record);
    if (names.locals.empty()) return nullptr;
    if (!localBindings) {
      auto &index = localBindings.emplace();
      for (std::size_t i = 0; i < names.locals.size(); ++i) {
        if ((i & 255u) == 0) checkStop(c);
        index.add(names.locals[i], i, activeProfile());
      }
    }
    return localBindings->find(names.locals, name, record);
  }
  bool bindOracleCollectionSubscript(const ModelSelect &query, ModelExpression &call, bool procedural) {
    if (c.dialect != Dialect::Oracle || c.options.extension != SqlExtension::None)
      return false;
    if (!procedural && names.environment == SemanticEnvironment::Sql &&
        builtinOperator(c.dialect, call.name, call.nameQuoted, call.argumentCount()))
      return false;
    const auto *source = localBinding(call.name);
    auto collection = source ? source->oracleCollection : nullptr;
    if (!collection && !source && call.name.size() > 1) {
      for (auto size = std::min<std::size_t>(2, call.name.size() - 1); size > 0; --size) {
        const auto first = call.name.begin() + size;
        source = localBinding(std::vector<std::string>(call.name.begin(), first), true);
        if (!source) continue;
        const auto field = findProceduralRecordField(source->recordDefinition, first, call.name.end());
        if (field.column && field.column->oracleCollection) {
          collection = field.column->oracleCollection;
          call.localRecordMember = true;
          call.localRecordMembers = static_cast<std::uint8_t>(call.name.size() - size);
        }
        break;
      }
    }
    if (!source || !source->symbol || !collection) return false;
    if (call.operands.size() != 1 || query.expressions.at(call.operands.front()).kind == ExprKind::NamedArgument) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin, "a collection subscript requires one positional index");
      return true;
    }
    call.localSymbol = source->symbol;
    call.oracleCollectionSubscript = true;
    call.routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
    call.oracleSubscriptReceiver = std::move(collection);
    call.oracleCollectionValue = call.oracleSubscriptReceiver->elementCollection;
    call.type = valueCategory(*call.routineType);
    return true;
  }
  void bindOracleCollectionAccess(ModelSelect &query, ModelExpression &value) {
    const auto &receiver = query.expressions.at(value.operands.front());
    if (!receiver.localSymbol && !receiver.oracleCollectionValue && !receiver.oracleSubscriptReceiver) {
      c.report(DiagnosticCode::UnsupportedSyntax, value.origin,
               "PL/SQL collection access requires a bound local collection");
      return;
    }
    value.localSymbol = receiver.localSymbol;
    ProceduralRecordField receiverField;
    if (receiver.kind == ExprKind::OracleRecordField)
      receiverField = findProceduralRecordField(receiver.localRecord, receiver.name.begin(), receiver.name.end());
    if (value.kind == ExprKind::OracleNestedCollectionElement) {
      auto collection = receiver.oracleCollectionValue;
      if (!collection) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the indexed PL/SQL value is not a collection");
        return;
      }
      value.oracleCollectionSubscript = true;
      value.routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
      value.oracleSubscriptReceiver = std::move(collection);
      value.oracleCollectionValue = value.oracleSubscriptReceiver->elementCollection;
    } else {
      value.localRecord = receiver.oracleSubscriptReceiver ? receiver.oracleSubscriptReceiver->elementRecord
                                                            : receiverField.nested;
      if (!value.localRecord && receiver.routineType &&
          (receiver.routineType->family != TypeFamily::Unknown ||
           (receiver.oracleSubscriptReceiver && receiver.oracleSubscriptReceiver->elementCollection))) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the PL/SQL value is not a record");
        return;
      }
      const auto field = findProceduralRecordField(value.localRecord, value.name.begin(), value.name.end());
      if (field.missing) {
        c.report(DiagnosticCode::UnknownColumn, value.origin, "field not found in PL/SQL record: " + value.name.front());
        return;
      }
      if (field.column) {
        value.routineType = field.column->sqlType;
        value.oracleCollectionValue = field.column->oracleCollection;
      }
    }
    if (value.routineType) value.type = valueCategory(*value.routineType);
  }
  void bindOracleExceptionStatus(const ModelSelect &query, ModelExpression &expression) {
    if (c.dialect != Dialect::Oracle || c.options.extension != SqlExtension::None ||
        names.environment == SemanticEnvironment::Sql || expression.localSymbol ||
        (expression.kind != ExprKind::Name && expression.kind != ExprKind::Call))
      return;
    const auto builtin = oracleExceptionStatusName(expression.name);
    if (builtin.empty() || std::any_of(names.routines.begin(), names.routines.end(), [&](const auto &routine) {
          return oracleLocalRoutineMatches(routine, expression.name);
        }))
      return;
    const bool code = builtin == "SQLCODE";
    expression.kind = ExprKind::OracleExceptionStatus;
    expression.value = builtin;
    expression.type = code ? ValueType::Integer : ValueType::String;
    expression.routineVolatility = FunctionVolatility::Volatile;
    if (expression.operands.size() > (code ? 0u : 1u))
      c.report(DiagnosticCode::RoutineArgumentCount, expression.origin,
               code ? "SQLCODE takes no arguments" : "SQLERRM takes at most one error code");
    else if (!expression.operands.empty() &&
             query.expressions.at(expression.operands.front()).kind == ExprKind::NamedArgument)
      c.report(DiagnosticCode::RoutineArgumentName, expression.origin, "SQLERRM requires a positional error code");
  }
  const ExternalSymbol *oracleCollectionReceiver(const std::vector<std::string> &name,
                                                  std::vector<std::string> &receiver) {
    if (c.dialect != Dialect::Oracle || c.options.extension != SqlExtension::None ||
        name.size() < 2 || name.size() > 3 ||
        (!names.localScope && names.locals.empty())) return nullptr;
    receiver.assign(name.begin(), std::prev(name.end()));
    const auto *local = localBinding(receiver);
    return local && local->symbol && local->oracleCollection ? local : nullptr;
  }
  bool validOracleCollectionMethod(const ModelSelect &query, const ExternalSymbol &receiver,
                                   const OracleCollectionMethodSpec &method, const std::vector<ExprId> &arguments,
                                   bool procedure, SourceRange origin) {
    const auto report = [&](DiagnosticCode code, std::string message) {
      c.report(code, origin, std::move(message));
      return false;
    };
    if (query.context.environment == SemanticEnvironment::Sql)
      return report(DiagnosticCode::InvalidQueryShape, "Oracle collection methods can only be used in PL/SQL");
    if (method.procedure() != procedure)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) +
          (procedure ? " returns a value and cannot be invoked as a procedure" : " must be invoked as a procedure"));
    if (procedure && !receiver.writable)
      return report(DiagnosticCode::InvalidQueryShape, "a collection procedure cannot modify a read-only receiver");
    const auto maximum = method.maxArguments(receiver.oracleCollection->kind);
    if (!maximum)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) + " is unavailable for this collection type");
    if (arguments.size() < method.minimum || arguments.size() > *maximum)
      return report(DiagnosticCode::RoutineArgumentCount, "wrong number of arguments for " + std::string(method.name));
    for (const auto argument : arguments)
      if (query.expressions.at(argument).kind == ExprKind::NamedArgument)
        return report(DiagnosticCode::RoutineArgumentName, "Oracle collection methods require positional arguments");
    return true;
  }
  bool bindOracleCollectionProcedure(ModelStatement &query) {
    std::vector<std::string> receiver;
    const auto *local = oracleCollectionReceiver(query.routine, receiver);
    if (!local) return false;
    const auto *method = oracleCollectionMethodSpec(query.routine.back());
    if (!method)
      c.report(DiagnosticCode::UnknownRoutine, query.origin, "unknown Oracle collection method: " + query.routine.back());
    else if (validOracleCollectionMethod(query, *local, *method, query.arguments, true, query.origin))
      query.oracleCollectionProcedure = OracleCollectionProcedure{method->method, local->symbol};
    return true;
  }
  bool bindOracleCollectionMethod(const ModelSelect &query, ModelExpression &access,
                                  const Visible &visible, const Frames &outer) {
    if (access.localSymbol) return false;
    std::vector<std::string> receiver;
    const auto *local = oracleCollectionReceiver(access.name, receiver);
    if (!local) return false;
    if (query.context.environment == SemanticEnvironment::Sql) {
      const auto aliasVisible = [&](const ModelSelect &owner, const Visible &tables) {
        return std::any_of(tables.begin(), tables.end(), [&](auto table) { return matchesTable(owner, table, receiver); });
      };
      if (aliasVisible(query, visible) || std::any_of(outer.begin(), outer.end(), [&](const auto &scope) {
            return aliasVisible(*scope.query, scope.visible);
          })) return false;
    }
    const auto *method = oracleCollectionMethodSpec(access.name.back());
    if (!method) {
      if (query.context.environment == SemanticEnvironment::Sql) return false;
      c.report(DiagnosticCode::UnknownRoutine, access.origin, "unknown Oracle collection method: " + access.name.back());
      return true;
    }
    if (!validOracleCollectionMethod(query, *local, *method, access.operands, false, access.origin)) return true;
    SqlType result;
    using Result = OracleCollectionMethodSpec::Result;
    if (method->result == Result::Index) {
      result = local->oracleCollection->index;
      result.nullability = Nullability::Nullable;
    } else if (method->result == Result::Boolean) {
      result = categoryType(ValueType::Boolean, Nullability::NotNull);
    } else {
      result.family = TypeFamily::Integer;
      result.bits = 32;
      result.nullability = method->method == OracleCollectionMethod::Count ||
              local->oracleCollection->kind == OracleCollectionKind::Varray
          ? Nullability::NotNull : Nullability::Nullable;
    }
    access.localSymbol = local->symbol;
    access.oracleCollectionMethod = method->method;
    access.routineResolved = true;
    access.routineKind = RoutineKind::Scalar;
    access.type = valueCategory(result);
    access.routineType = std::make_shared<const SqlType>(std::move(result));
    return true;
  }
  QueryId lowerDuckDbMacroBody(const BasicDuckDbMacro<std::string, std::vector<std::string>> &macro,
                              const Statement &body, const Ctes &ctes, const Frames &outer) {
    struct RestoreLocalScope {
      NameResolutionContext &names;
      std::vector<ExternalSymbol> locals;
      std::shared_ptr<const LocalBindingScope> scope;
      std::optional<LocalBindingIndex> &index;
      std::optional<LocalBindingIndex> enclosingIndex;
      LocalNamePolicy policy;
      ~RestoreLocalScope() {
        names.locals = std::move(locals);
        names.localScope = std::move(scope);
        index = std::move(enclosingIndex);
        names.localPolicy = policy;
      }
    } restore{names, std::move(names.locals), std::move(names.localScope),
              localBindings, std::move(localBindings), names.localPolicy};
    localBindings.reset();
    names.localPolicy = LocalNamePolicy::PreferLocals;
    for (const auto &parameter : macro.parameters) {
      ExternalSymbol symbol;
      symbol.name = {parameter.name};
      symbol.symbol = static_cast<std::uint32_t>(names.locals.size() + 1);
      if (parameter.type) {
        const auto type = resolveDeclaredType(*parameter.type, activeProfile(), TypeUse::Signature);
        if (!type.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, parameter.type->origin, type.error);
        symbol.type = valueCategory(type.type);
        symbol.sqlType = std::make_shared<const SqlType>(type.type);
      }
      names.locals.push_back(std::move(symbol));
    }
    const auto id = run(body, ctes, outer, nullptr);
    const auto &query = c.model.queries.at(id - 1);
    if (!macro.table && query.tables.empty())
      for (const auto &expression : query.expressions)
        if (expression.kind == ExprKind::Name && !expression.name.empty() && !expression.localSymbol &&
            !expression.duckDbLambdaSymbol && !expression.binding)
          c.report(DiagnosticCode::UnknownColumn, expression.origin,
                   "unknown DuckDB macro parameter: " + expression.name.front());
    return id;
  }
  void lowerPostgresSchemaElements(const PgNamespaceSyntax &syntax, ModelDdl &ddl) {
    auto ns = std::make_shared<ModelPgNamespace>(*ddl.postgresNamespace);
    struct RestoreScope {
      const CatalogSnapshot *&catalog;
      const CatalogSnapshot *parent;
      NameResolutionContext &names;
      NameResolutionContext enclosing;
      ~RestoreScope() { catalog = parent; names = std::move(enclosing); }
    } restore{catalog, catalog, names, names};
    if (!ddl.name.empty()) {
      const auto path = names.postgresSearchPath;
      auto elements = std::make_shared<std::vector<PgSearchPathEntry>>();
      names.schema = ddl.name.front();
      elements->push_back({names.schema});
      if (path) {
        for (const auto &entry : *path)
          if (entry.name != names.schema) elements->push_back(entry);
      } else if (!restore.enclosing.schema.empty() && restore.enclosing.schema != names.schema) {
        elements->push_back({restore.enclosing.schema});
      }
      names.postgresSearchPath = std::move(elements);
      names.postgresSearchPathUnknown = false;
    } else {
      names.schema.clear();
      names.postgresSearchPath.reset();
      names.postgresSearchPathUnknown = true;
    }
    ScriptContext scoped(c.dialect, ddl.name.empty() ? nullptr : catalog, names);
    catalog = &scoped;

    // Released versions through PostgreSQL 19 run each class in order when
    // deploying a compound schema definition, preserving order within a class.
    std::array<std::vector<QueryId>, 6> batches;
    for (const auto id : syntax.elements) {
      const auto &element = c.ast.query(id);
      std::size_t phase = 5;
      if (element.trigger) phase = 4;
      else if (element.ddl) {
        switch (element.ddl->object) {
        case ObjectKind::Sequence: phase = 0; break;
        case ObjectKind::Table: phase = 1; break;
        case ObjectKind::View: phase = 2; break;
        case ObjectKind::Index: phase = 3; break;
        default: break;
        }
      }
      batches[phase].push_back(id);
    }
    for (const auto &batch : batches)
      for (const auto id : batch) {
        checkStop(c);
        const auto before = c.diagnostics.size();
        const auto model = run(c.ast.query(id));
        ns->elements.push_back(model);
        if (c.diagnostics.size() == before)
          if (const auto error = scoped.observe(c.model, model)) {
            c.report(error->code, error->range, error->message);
            if (error->code == DiagnosticCode::ResourceLimit) throw CompilationAborted{};
          }
      }
    ddl.postgresNamespace = std::move(ns);
  }
  [[noreturn]] void limit(const char *message) {
    c.report(DiagnosticCode::ResourceLimit, {}, message);
    throw CompilationAborted{};
  }
  void addInspectionOutput(ModelStatement &statement, TableDefinition definition) {
    chargeColumns(definition.columns.size());
    ModelTable output;
    output.name = {definition.name};
    output.pseudo = true;
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    statement.scope.tables.push_back({output.name.front(), 0});
    statement.tables.push_back(std::move(output));
    ModelRelation leaf;
    statement.relations.push_back(leaf);
    statement.from = RelationId(statement.relations.size());
  }

  void chargeColumns(std::size_t count) {
    checkStop(c);
    if (count > c.options.limits.columnsPerQuery ||
        count > c.options.limits.inferredColumns - inferredColumns)
      limit("inferred column budget exceeded");
    inferredColumns += count;
  }
  std::shared_ptr<const Shape> shapeForTables(const ModelSelect &m,
                                              const Visible &visible) {
    auto shape = std::make_shared<Shape>();
    for (auto i : visible) {
      const auto &t = m.tables.at(i);
      if (!t.definition) {
        shape->complete = false;
        shape->arityKnown = false;
        continue;
      }
      chargeColumns(t.definition->columns.size());
      shape->complete &= t.definition->complete;
      shape->arityKnown &= t.definition->arityKnown;
      for (std::size_t j = 0; j < t.definition->columns.size(); ++j) {
        const auto &col = t.definition->columns[j];
        if (t.sqliteJsonWalk && col.name == "rowid") continue;
        shape->columns.push_back({col.name, col.type, {{i, j, m.id}}, col.hidden});
      }
    }
    return shape;
  }
  void bindPostgresReturning(const PostgresReturning<NamePart> &syntax,
                             ModelStatement &m, Visible &visible) {
    auto &output = m.postgresReturning.emplace();
    output.origin = syntax.origin;
    if (!c.options.postgresAtLeast(18)) return;
    std::set<std::string> names;
    for (const auto index : visible) names.insert(m.scope.tables.at(index).name);
    std::set<DmlRowVersion> versions;
    const auto append = [&](DmlRowVersion version, std::string label) {
      auto row = *m.target;
      row.name = {label};
      row.alias = std::move(label);
      row.pseudo = true;
      row.rowVersion = version;
      visible.push_back(m.tables.size());
      m.scope.tables.push_back({row.alias, m.tables.size()});
      m.tables.push_back(std::move(row));
    };
    for (const auto &alias : syntax.aliases) {
      checkStop(c);
      auto label = identifier(c, alias.name);
      output.aliases.push_back({alias.version, label, alias.origin});
      if (!versions.insert(alias.version).second) {
        c.report(DiagnosticCode::DuplicateAlias, alias.origin, "OLD or NEW may be specified only once in RETURNING WITH");
      } else if (!names.insert(label).second) {
        c.report(DiagnosticCode::DuplicateAlias, alias.name.range, "RETURNING row alias conflicts with another relation: " + label);
      } else append(alias.version, std::move(label));
    }
    // Explicit aliases take precedence. Existing relations can also hide the
    // implicit old/new names without making the RETURNING list ambiguous.
    for (const auto &[version, label] : {std::pair{DmlRowVersion::Old, "old"}, std::pair{DmlRowVersion::New, "new"}})
      if (!versions.count(version) && names.insert(label).second) append(version, label);
  }
  ModelTable insertedRow(const ModelStatement &m, const ModelConflict &arm) {
    ModelTable incoming;
    incoming.name = {arm.rowAlias};
    incoming.alias = arm.rowAlias;
    incoming.pseudo = true;
    const auto &target = m.target->definition;
    auto written = m.columns;
    if (m.insertSource == InsertSource::Assignments) {
      for (const auto &assignment : m.assignments)
        written.push_back(m.expressions.at(assignment.targets.front()).name.back());
    } else if (written.empty() && target && target->complete && !m.rows.empty() &&
               m.rows.front().size() == target->columns.size()) {
      for (const auto &column : target->columns)
        written.push_back(column.name);
    }
    const auto &names = arm.columnAliases.empty() ? written : arm.columnAliases;
    TableDefinition shape;
    shape.name = arm.rowAlias;
    shape.complete = shape.arityKnown = !names.empty();
    chargeColumns(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
      checkStop(c);
      ColumnDefinition field;
      if (target && i < written.size()) {
        const auto column = std::find_if(target->columns.begin(), target->columns.end(),
            [&](const auto &candidate) { return columnEquals(candidate.name, written[i]); });
        if (column != target->columns.end()) field = *column;
      }
      field.name = names[i];
      shape.columns.push_back(std::move(field));
    }
    incoming.definition = std::make_shared<const TableDefinition>(std::move(shape));
    return incoming;
  }
  std::vector<std::shared_ptr<const Shape>>
  relationShapes(const ModelSelect &m) {
    std::vector<std::shared_ptr<const Shape>> shapes;
    for (const auto &r : m.relations) {
      checkStop(c);
      if (!r.left) {
        shapes.push_back(shapeForTables(m, {r.table}));
        continue;
      }
      const auto &a = *shapes.at(r.left - 1);
      const auto &b = *shapes.at(r.right - 1);
      auto out = std::make_shared<Shape>();
      out->complete = a.complete && b.complete;
      out->arityKnown = a.arityKnown && b.arityKnown;
      if (c.dialect == Dialect::SQLite) {
        sqliteJoinColumns(m, r, a, b, *out);
        chargeColumns(out->columns.size());
        shapes.push_back(std::move(out));
        continue;
      }
      auto usingNames = r.usingColumns;
      if (r.natural)
        for (const auto &col : a.columns)
          if (std::any_of(b.columns.begin(), b.columns.end(),
                          [&](const auto &other) {
                            return columnEquals(other.name, col.name);
                          }))
            usingNames.push_back(col.name);
      std::vector<std::string> merged;
      for (const auto &name : usingNames) {
        if (std::any_of(merged.begin(), merged.end(), [&](const auto &item) {
              return columnEquals(item, name);
            })) {
          c.report(DiagnosticCode::DuplicateAlias, m.origin,
                   "duplicate USING column: " + name);
          continue;
        }
        merged.push_back(name);
        std::vector<ShapeColumn> left, right;
        for (const auto &col : a.columns)
          if (columnEquals(col.name, name))
            left.push_back(col);
        for (const auto &col : b.columns)
          if (columnEquals(col.name, name))
            right.push_back(col);
        if ((a.complete && left.size() != 1) ||
            (b.complete && right.size() != 1)) {
          c.report(DiagnosticCode::UnknownColumn, m.origin,
                   "USING column must occur once on each side: " + name);
          continue;
        }
        if (left.size() == 1 && right.size() == 1) {
          auto col = left.front();
          col.bindings.insert(col.bindings.end(),
                              right.front().bindings.begin(),
                              right.front().bindings.end());
          if (col.type != right.front().type)
            col.type = ValueType::Unknown;
          out->columns.push_back(std::move(col));
        }
      }
      for (const auto *side : {&a, &b})
        for (const auto &col : side->columns)
          if (!std::any_of(merged.begin(), merged.end(), [&](const auto &item) {
                return columnEquals(item, col.name);
              }))
            out->columns.push_back(col);
      chargeColumns(out->columns.size());
      shapes.push_back(std::move(out));
    }
    return shapes;
  }
  void sqliteJoinColumns(const ModelSelect &m, const ModelRelation &relation,
                         const Shape &left, const Shape &right, Shape &out) {
    const bool keepRight = relation.join == JoinKind::Right;
    const bool full = relation.join == JoinKind::Full;
    out.hasRightOuter = left.hasRightOuter || right.hasRightOuter || keepRight || full;
    out.columns = left.columns;
    if (!relation.natural && relation.usingColumns.empty()) {
      out.columns.insert(out.columns.end(), right.columns.begin(), right.columns.end());
      return;
    }

    using Positions = std::map<std::string, std::vector<std::size_t>>;
    const auto positions = [&](const Shape &input) {
      Positions result;
      for (std::size_t i = 0; i < input.columns.size(); ++i) {
        if ((i & 255u) == 0) checkStop(c);
        if (input.columns[i].hidden && relation.natural) continue;
        result[asciiUpper(input.columns[i].name)].push_back(i);
      }
      return result;
    };
    const auto leftPositions = positions(left), rightPositions = positions(right);
    std::set<std::string> keys;
    for (const auto &name : relation.usingColumns) keys.insert(asciiUpper(name));
    if (relation.natural)
      for (const auto &entry : rightPositions)
        if (leftPositions.count(entry.first)) keys.insert(entry.first);

    std::vector<bool> omitRight(right.columns.size());
    for (const auto &key : keys) {
      checkStop(c);
      const auto a = leftPositions.find(key), b = rightPositions.find(key);
      if ((left.complete && a == leftPositions.end()) || (right.complete && b == rightPositions.end())) {
        c.report(DiagnosticCode::UnknownColumn, m.origin, "USING column must occur on each side: " + key);
        continue;
      }
      if (a == leftPositions.end() || b == rightPositions.end()) {
        out.arityKnown = false;
        continue;
      }
      if ((left.hasRightOuter || keepRight || full) && (a->second.size() != 1 || b->second.size() != 1)) {
        c.report(DiagnosticCode::AmbiguousColumn, m.origin, "ambiguous SQLite USING column with right or full join: " + key);
        continue;
      }
      const auto rightIndex = b->second.front();
      omitRight[rightIndex] = true;
      auto &column = out.columns[a->second.front()];
      const auto &source = right.columns[rightIndex];
      if (keepRight) {
        column.bindings = source.bindings;
        column.type = source.type;
      } else if (full) {
        column.bindings.insert(column.bindings.end(), source.bindings.begin(), source.bindings.end());
        if (column.type != source.type) column.type = ValueType::Unknown;
      }
    }
    for (std::size_t i = 0; i < right.columns.size(); ++i)
      if (!omitRight[i]) out.columns.push_back(right.columns[i]);
  }
  bool mysqlColumnNames() const {
    return isMySqlDialect(c.dialect);
  }
  void validateFirebirdUpsert(const ModelStatement &model, const Statement &statement,
                             const TableDefinition *definition) {
    const auto &keys = model.firebirdUpsert->matching;
    validateTargetColumns(keys, statement.firebirdUpsert->matching, definition, "MATCHING");
    const auto *matching = keys.empty()
        ? (definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr) : &keys;
    if (!matching) return;
    if (matching->empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, statement.target->range,
               "Firebird UPDATE OR INSERT requires MATCHING when the target has no primary key");
      return;
    }
    if (model.columns.empty()) return;
    for (std::size_t i = 0; i < matching->size(); ++i)
      if (std::none_of(model.columns.begin(), model.columns.end(),
                       [&](const auto &column) { return columnEquals(column, (*matching)[i]); })) {
        const auto origin = keys.empty() ? statement.target->range : statement.firebirdUpsert->matching[i].range;
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "Firebird matching column requires a supplied value: " + (*matching)[i]);
      }
  }
  bool columnEquals(std::string_view a, std::string_view b) const {
    return a == b || (catalog && catalog->columnNameEquals(a, b)) ||
           ((mysqlColumnNames() || c.dialect == Dialect::SQLite || c.dialect == Dialect::Trino ||
             c.dialect == Dialect::GoogleSql || c.dialect == Dialect::SparkSql ||
             c.options.extension == SqlExtension::DuckDb || caseInsensitiveIdentifiers(c.dialect)) &&
            asciiUpper(a) == asciiUpper(b));
  }
  bool declaredColumnEquals(const ColumnDefinition &column, std::string_view name) const {
    return columnEquals(column.name, name) ||
           (column.db2iSystemColumn && columnEquals(column.db2iSystemColumn->name, name));
  }
  void validateTargetColumns(const std::vector<std::string> &columns,
                             const std::vector<NamePart> &written,
                             const TableDefinition *def,
                             std::string_view operation) {
    if (columns.size() > c.options.limits.columnsPerQuery) {
      c.report(DiagnosticCode::ResourceLimit,
               written[c.options.limits.columnsPerQuery].range,
               std::string(operation)+" target column limit exceeded");
      return;
    }
    std::set<std::string> seen;
    std::set<std::size_t> matched;
    for (std::size_t i = 0; i < columns.size(); ++i) {
      checkStop(c);
      const auto &col = columns[i];
      bool duplicate = !seen.insert(mysqlColumnNames() ? asciiUpper(col) : col).second;
      bool missing = false;
      if (def && !duplicate) {
        const auto found = std::find_if(def->columns.begin(), def->columns.end(),
            [&](const auto &declared) { return declaredColumnEquals(declared, col); });
        if (found != def->columns.end())
          duplicate = !matched.insert(found - def->columns.begin()).second;
        else
          missing = def->complete;
      }
      if (duplicate) {
        c.report(DiagnosticCode::InvalidQueryShape, written[i].range,
                 "duplicate " + std::string(operation) + " column: " + col);
      } else if (missing) {
        c.report(DiagnosticCode::UnknownColumn, written[i].range,
                 "unknown " + std::string(operation) + " column: " + col);
      }
    }
  }
  void validateDamengIdentityWrites(const ModelSelect &m, const Statement &syntax) {
    if (!m.target || !m.target->definition || !m.target->definition->damengGeneratedColumn ||
        m.target->definition->damengGeneratedColumn->kind == IdentityKind::None)
      return;
    const auto &definition = *m.target->definition;
    const auto &generated = *definition.damengGeneratedColumn;
    const bool manualIdentity = generated.kind == IdentityKind::Identity;
    const auto validateUpdate = [&](const std::vector<Assignment> &assignments) {
      if (!manualIdentity) return;
      for (const auto &assignment : assignments)
        for (const auto id : assignment.targets) {
          const auto &target = m.expressions.at(id);
          if (!target.name.empty() && columnEquals(target.name.back(), generated.name))
            c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                     "Dameng identity columns cannot be updated");
        }
    };
    const auto &state = m.context.damengIdentityInsert;
    const bool matchingState = state && state->enabled && !state->table.empty() &&
        relationEquals(state->table.back(), definition.name) &&
        (state->table.size() < 2 || definition.schema.empty() ||
         relationEquals(state->table.front(), definition.schema));
    const auto writtenColumn = [&](const std::vector<std::string> &columns) {
      return std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
        return columnEquals(column, generated.name);
      });
    };
    const auto validateExplicit = [&](SourceRange origin) {
      if (manualIdentity && state && !matchingState)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "explicit identity values require SET IDENTITY_INSERT ON for this table");
    };
    const auto validateValue = [&](ExprId id) {
      const auto &value = m.expressions.at(id);
      if (value.kind == ExprKind::Default || (manualIdentity && value.kind == ExprKind::Null &&
                                              matchingState && !state->replaceNull))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 value.kind == ExprKind::Default ? "Dameng auto-generated keys cannot use DEFAULT" :
                     "NULL identity values require WITH REPLACE NULL");
    };
    const auto implicitAutoOrdinal = [&]() {
      std::size_t index = 0;
      if (!definition.complete || !definition.arityKnown || manualIdentity)
        return std::optional<std::size_t>{};
      for (const auto &field : definition.columns) {
        if (field.hidden) continue;
        if (columnEquals(field.name, generated.name)) return std::optional<std::size_t>{index};
        ++index;
      }
      return std::optional<std::size_t>{};
    };
    if (m.kind == StatementKind::Update) validateUpdate(m.assignments);
    if (m.kind == StatementKind::Insert) {
      std::optional<std::size_t> index;
      if (m.columns.empty()) index = implicitAutoOrdinal();
      else if (const auto match = writtenColumn(m.columns); match != m.columns.end()) {
        index = static_cast<std::size_t>(match - m.columns.begin());
        validateExplicit(syntax.columns[*index].range);
      }
      if (index)
        for (const auto &row : m.rows)
          if (*index < row.size()) validateValue(row[*index]);
    }
    for (const auto &arm : m.mergeClauses) {
      validateUpdate(arm.assignments);
      const auto match = writtenColumn(arm.columns);
      if (match != arm.columns.end()) {
        const auto index = static_cast<std::size_t>(match - arm.columns.begin());
        validateExplicit(arm.origin);
        if (index < arm.values.size()) validateValue(arm.values[index]);
      } else if (arm.columns.empty()) {
        const auto index = implicitAutoOrdinal();
        if (index && *index < arm.values.size()) validateValue(arm.values[*index]);
      }
    }
  }
  void validateH2GeneratedValueRows(const ModelSelect &m, const TableDefinition &table) {
    if (std::all_of(table.columns.begin(), table.columns.end(), [](const auto &column) { return column.writable; }))
      return;
    std::vector<std::pair<std::size_t, std::string_view>> generated;
    if (m.columns.empty()) {
      if (!table.complete || !table.arityKnown) return;
      std::size_t index = 0;
      for (const auto &column : table.columns) {
        if (column.hidden) continue;
        if (!column.writable) generated.emplace_back(index, column.name);
        ++index;
      }
    } else for (std::size_t index = 0; index < m.columns.size(); ++index) {
      checkStop(c);
      const auto &name = m.columns[index];
      if (std::any_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
            return !column.writable && columnEquals(column.name, name);
          })) generated.emplace_back(index, name);
    }
    for (const auto &row : m.rows) {
      checkStop(c);
      for (const auto &[index, name] : generated) {
        if (index >= row.size()) continue;
        const auto &value = m.expressions.at(row[index]);
        if (value.kind != ExprKind::Default)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "H2 generated column only accepts DEFAULT in a VALUES row: " + std::string(name));
      }
    }
  }
  void validateHsqlDbInsertPeriodValues(const ModelStatement &statement, const TableDefinition &table) {
    if (statement.identityOverride == IdentityOverride::User ||
        (statement.columns.empty() && (!table.complete || !table.arityKnown))) return;
    const auto columnCount = statement.columns.empty() ? table.columns.size() : statement.columns.size();
    for (std::size_t i = 0; i < columnCount; ++i) {
      checkStop(c);
      const auto column = statement.columns.empty() ? table.columns.begin() + i
          : std::find_if(table.columns.begin(), table.columns.end(),
                         [&](const auto &entry) { return columnEquals(entry.name, statement.columns[i]); });
      if (column == table.columns.end() || !column->hsqlDbBoundary) continue;
      for (const auto &row : statement.rows) {
        if (i >= row.size()) continue;
        const auto &value = statement.expressions.at(row[i]);
        if (value.kind != ExprKind::Default)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "HyperSQL period column " + column->name + " requires DEFAULT or OVERRIDING USER VALUE");
      }
    }
  }

  void validateVerticaProjection(ModelStatement &statement, const ModelSelect &source) {
    const auto &ddl = *statement.ddl;
    const auto &projection = *ddl.verticaProjection;
    const auto &anchor = source.tables.front();
    if (anchor.definition && anchor.definition->kindKnown && anchor.definition->kind != ObjectKind::Table)
      c.report(DiagnosticCode::InvalidQueryShape, anchor.sourceNameOrigin,
               "Vertica projection requires a physical anchor table");
    const auto contextName = [&](const auto &name, std::size_t position) -> std::string_view {
      if (name.size() >= position) return name[name.size() - position];
      return position == 3 ? statement.context.database : statement.context.schema;
    };
    for (std::size_t position : {2, 3}) {
      const auto target = contextName(ddl.name, position);
      const auto origin = contextName(anchor.name, position);
      if (!target.empty() && !origin.empty() && !relationEquals(target, origin))
        c.report(DiagnosticCode::InvalidQueryShape, anchor.sourceNameOrigin,
                 "a Vertica projection and its anchor table must share database and schema");
    }
    const auto features = inspectQueryFeatures(source, c.dialect, c.options.limits.nodes, c.options.shouldStop);
    if (features && (features->window ||
        (features->aggregate && projection.kind != VerticaProjectionKind::LiveAggregate)))
      c.report(DiagnosticCode::InvalidQueryShape, source.origin,
               "Vertica projection window functions are unavailable and aggregates require GROUP BY");
    auto shape = output(source);
    if (!projection.columns.empty() && shape.arityKnown && projection.columns.size() != shape.columns.size())
      c.report(DiagnosticCode::InvalidQueryShape, projection.origin,
               "Vertica projection column list must match the SELECT output width");
    std::set<std::string> names;
    for (const auto &column : projection.columns) {
      checkStop(c);
      if (!names.insert(asciiUpper(column.name)).second)
        c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Vertica projection column: " + column.name);
    }
    for (std::size_t i = 0; i < std::min(shape.columns.size(), projection.columns.size()); ++i)
      shape.columns[i].name = projection.columns[i].name;
    for (auto &column : shape.columns) column.writable = false;
    shape.kind = ObjectKind::Projection;
    shape.verticaProjectionEnabled = true;
    shape.verticaProjectionHasRange = projection.lower &&
        (statement.expressions.at(projection.lower).kind != ExprKind::Null ||
         statement.expressions.at(projection.upper).kind != ExprKind::Null);
    if (shape.arityKnown && !projection.columns.empty() && projection.columns.size() == shape.columns.size())
      shape.complete = true;
    chargeColumns(shape.columns.size());
    statement.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(shape));
    const auto boundColumn = [&](ExprId id) -> std::optional<ColumnBinding> {
      const auto &expression = source.expressions.at(id);
      if (expression.outputColumn && *expression.outputColumn < source.projections.size())
        return source.expressions.at(source.projections[*expression.outputColumn].expression).binding;
      return expression.binding;
    };
    const auto verifyOrder = [&](ExprId id, std::size_t position) {
      if (position >= source.projections.size()) return;
      const auto actual = boundColumn(id);
      const auto expected = boundColumn(source.projections[position].expression);
      if (actual && expected &&
          std::tie(actual->scope, actual->table, actual->column) != std::tie(expected->scope, expected->table, expected->column))
        c.report(DiagnosticCode::InvalidQueryShape, source.expressions.at(id).origin,
                 "Vertica projection partition, grouping and Top-K ordering keys must follow SELECT list order");
    };
    if (source.limitBy) {
      std::size_t position = 0;
      for (const auto key : source.limitBy->keys) verifyOrder(key, position++);
      for (const auto &key : source.limitBy->order) verifyOrder(key.expression, position++);
    } else {
      for (std::size_t i = 0; i < source.groupBy.size(); ++i) verifyOrder(source.groupBy[i], i);
    }
  }

  void validateImplicitInsertWidth(const ModelSelect &m, std::size_t supplied,
                                   SourceRange origin) {
    if (!m.target || !m.target->definition || !m.target->definition->complete ||
        !m.target->definition->arityKnown)
      return;
    const auto &definition = *m.target->definition;
    const auto &generated = definition.damengGeneratedColumn;
    const bool dameng = c.options.extension == SqlExtension::Dameng;
    const bool skipIdentity = dameng && generated && generated->kind == IdentityKind::Identity;
    const auto width = static_cast<std::size_t>(std::count_if(definition.columns.begin(), definition.columns.end(),
        [&](const auto &field) {
          return !field.hidden && (field.writable || c.dialect == Dialect::H2) &&
              (!skipIdentity || !columnEquals(generated->name, field.name));
        }));
    if (c.dialect == Dialect::H2 && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "H2 VALUES without a target list requires one value per visible column");
    else if (c.dialect == Dialect::HsqlDb && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "HyperSQL INSERT without a target list requires one value per visible column");
    else if (c.dialect == Dialect::Derby && m.kind == StatementKind::Merge && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Derby MERGE INSERT requires one value per implied target column");
    else if (c.dialect == Dialect::Db2 && m.kind == StatementKind::Merge && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Db2 MERGE INSERT without a column list must supply one value per visible target column");
    else if (c.dialect == Dialect::KsqlDb && m.insertSource == InsertSource::Values && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "ksqlDB INSERT VALUES without a column list must supply every key and value column");
    else if (dameng && generated && generated->kind != IdentityKind::None && supplied < width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Dameng INSERT without a column list must supply every writable column");
    else if (supplied > width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "INSERT supplies more values than the target has columns");
  }
  bool relationEquals(std::string_view a, std::string_view b) const {
    if (c.dialect == Dialect::SQLite || c.dialect == Dialect::Trino || c.dialect == Dialect::GoogleSql ||
        c.dialect == Dialect::SparkSql || c.options.extension == SqlExtension::DuckDb ||
        caseInsensitiveIdentifiers(c.dialect))
      return asciiUpper(a) == asciiUpper(b);
    return catalog ? catalog->relationNameEquals(a, b) : a == b;
  }
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> lowerInformixLocation(
      const std::shared_ptr<const BasicInformixRelationLocation<NamePart>> &syntax) const {
    if (!syntax) return {};
    auto location = std::make_shared<BasicInformixRelationLocation<std::string>>();
    location->origin = syntax->origin;
    if (syntax->database) location->database = identifier(c, *syntax->database);
    if (syntax->server) location->server = identifier(c, *syntax->server);
    return location;
  }
  std::string_view informixDatabase(const ModelSelect &query, const ModelTable &table) const {
    const auto *location = table.informixLocation.get();
    if (location && location->database) return *location->database;
    if (table.definition && !table.definition->database.empty()) return table.definition->database;
    return query.context.database;
  }
  bool distinctInformixRelations(const ModelSelect &query, const ModelTable &left, const ModelTable &right) const {
    if (!left.alias.empty() || !right.alias.empty() || left.query || right.query || left.pseudo || right.pseudo)
      return false;
    const auto server = [](const ModelTable &table) -> std::string_view {
      const auto *location = table.informixLocation.get();
      return location && location->server ? std::string_view(*location->server) : std::string_view{};
    };
    if (server(left) != server(right)) return true;
    const auto first = informixDatabase(query, left), second = informixDatabase(query, right);
    if (!relationEquals(first, second) && (!first.empty() || !second.empty())) return true;
    return left.name.size() > 1 && right.name.size() > 1 && !relationEquals(left.name.front(), right.name.front());
  }
  bool matchesTable(const ModelSelect &m, std::size_t i, const std::vector<std::string> &prefix,
                    const BasicInformixRelationLocation<std::string> *location = nullptr) const {
    const auto &t = m.tables[i];
    if (location) {
      if (t.query || t.pseudo || !t.alias.empty() || t.name.empty() || prefix.empty() ||
          !relationEquals(prefix.back(), t.name.back())) return false;
      const auto *source = t.informixLocation.get();
      if ((source && source->server) || location->server)
        if (!source || source->server != location->server || source->database != location->database)
          return false;
      const auto database = informixDatabase(m, t);
      if (location->database && !database.empty() && !relationEquals(*location->database, database))
        return false;
      if (prefix.size() == 1) return true;
      const std::string_view owner = t.name.size() > 1 ? t.name.front() :
          t.definition ? t.definition->schema : std::string_view{};
      return owner.empty() || relationEquals(prefix.front(), owner);
    }
    if (c.dialect == Dialect::Informix && !prefix.empty() && t.alias.empty() && t.informixLocation &&
        !m.context.database.empty() && !relationEquals(informixDatabase(m, t), m.context.database))
      return false;
    if (c.dialect == Dialect::Trino && t.alias.empty() && !t.name.empty() &&
        prefix.size() > 1 && prefix.size() <= 3) {
      if (prefix.size() <= t.name.size())
        return std::equal(prefix.rbegin(), prefix.rend(), t.name.rbegin(), [&](const auto &left, const auto &right) {
          return relationEquals(left, right);
        });
      const auto schema = t.definition ? t.definition->schema : m.context.schema;
      const auto database = t.definition ? t.definition->database : m.context.database;
      return !t.query && !t.pseudo && relationEquals(prefix.back(), t.name.back()) &&
          relationEquals(prefix[prefix.size() - 2], t.name.size() > 1 ? t.name[t.name.size() - 2] : schema) &&
          (prefix.size() == 2 || relationEquals(prefix.front(), database));
    }
    return (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
            oracleSchemaQualifiedRelation(t, prefix)) ||
           (t.pseudo && (c.dialect == Dialect::SQLServer || m.trigger) && prefix.size() == 1 &&
            asciiUpper(prefix[0]) == asciiUpper(t.alias)) ||
           (prefix.size() == 1 &&
            relationEquals(prefix[0], m.scope.tables[i].name)) ||
           (t.alias.empty() && prefix.size() == t.name.size() &&
            std::equal(prefix.begin(), prefix.end(), t.name.begin(),
                       [&](const auto &a, const auto &b) {
                         return relationEquals(a, b);
                       }));
  }
  void expandOracleGroupingWildcards(ModelSelect &m, const Visible &visible, const Shape &shape) {
    if (std::none_of(m.projections.begin(), m.projections.end(), [&](const auto &projection) {
          return m.expressions.at(projection.expression).kind == ExprKind::Star;
        }) || std::any_of(m.relations.begin(), m.relations.end(), [](const auto &relation) {
          return relation.natural || !relation.usingColumns.empty();
        })) return;

    struct Wildcard {
      std::size_t projection;
      std::vector<std::string> qualifier;
      std::vector<ColumnBinding> fields;
    };
    std::vector<Wildcard> expansions;
    std::set<std::size_t> checkedTables;
    std::size_t fieldCount = 0;
    const bool insensitiveColumns = catalog && catalog->columnNameEquals("a", "A");
    const bool insensitiveRelations = catalog && catalog->relationNameEquals("a", "A");
    const auto relationKey = [&](const std::string &name) { return insensitiveRelations ? asciiUpper(name) : name; };
    std::map<std::string, std::size_t> aliases;
    for (const auto table : visible) ++aliases[relationKey(m.scope.tables.at(table).name)];
    const auto knownTable = [&](std::size_t id) {
      if (!checkedTables.insert(id).second) return true;
      const auto &definition = m.tables.at(id).definition;
      if (!definition || !definition->complete || !definition->arityKnown) return false;
      std::set<std::string> names;
      for (const auto &column : definition->columns) {
        checkStop(c);
        if (column.name.empty() ||
            !names.insert(insensitiveColumns ? asciiUpper(column.name) : column.name).second)
          return false;
      }
      return true;
    };

    for (std::size_t i = 0; i < m.projections.size(); ++i) {
      checkStop(c);
      const auto &projection = m.projections[i];
      const auto &value = m.expressions.at(projection.expression);
      if (value.kind != ExprKind::Star) continue;
      if (!projection.alias.empty() || value.localRecordMember) return;
      Wildcard expansion{i, value.name, {}};
      if (!expansion.qualifier.empty()) expansion.qualifier.pop_back();
      if (expansion.qualifier.empty()) {
        if (m.projections.size() != 1) {
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "unqualified * must be the only Oracle SELECT item");
          return;
        }
        if (!shape.complete || !shape.arityKnown) return;
        for (const auto &column : shape.columns) {
          checkStop(c);
          if (column.hidden) continue;
          if (column.bindings.size() != 1 || column.bindings.front().scope != m.id) return;
          const auto binding = column.bindings.front();
          const auto &alias = m.scope.tables.at(binding.table).name;
          const auto match = aliases.find(relationKey(alias));
          if ((visible.size() > 1 && alias.empty()) || match == aliases.end() || match->second != 1 ||
              !knownTable(binding.table)) return;
          expansion.fields.push_back(binding);
        }
      } else {
        std::optional<std::size_t> table;
        for (const auto candidate : visible) {
          if (!matchesTable(m, candidate, expansion.qualifier)) continue;
          if (table) return;
          table = candidate;
        }
        if (!table || !knownTable(*table)) return;
        const auto &columns = m.tables.at(*table).definition->columns;
        for (std::size_t column = 0; column < columns.size(); ++column)
          if (!columns[column].hidden) expansion.fields.push_back({*table, column, m.id});
      }
      if (expansion.fields.empty()) return;
      fieldCount += expansion.fields.size();
      if (fieldCount > c.options.limits.columnsPerQuery ||
          m.expressions.size() + fieldCount > c.options.limits.nodes)
        limit("Oracle grouping wildcard expansion exceeds the column or expression limit");
      expansions.push_back(std::move(expansion));
    }

    const auto width = m.projections.size() - expansions.size() + fieldCount;
    if (width > c.options.limits.columnsPerQuery) limit("expanded Oracle SELECT list exceeds the column limit");
    chargeColumns(fieldCount);
    std::vector<ModelProjection> projection;
    projection.reserve(width);
    auto next = expansions.begin();
    for (std::size_t i = 0; i < m.projections.size(); ++i) {
      if (next == expansions.end() || next->projection != i) {
        projection.push_back(std::move(m.projections[i]));
        continue;
      }
      const auto origin = m.expressions.at(m.projections[i].expression).origin;
      for (const auto binding : next->fields) {
        checkStop(c);
        const auto &column = m.tables.at(binding.table).definition->columns.at(binding.column);
        ModelExpression field;
        field.kind = ExprKind::Name;
        field.origin = origin;
        field.name = next->qualifier;
        if (field.name.empty() && !m.scope.tables.at(binding.table).name.empty())
          field.name.push_back(m.scope.tables.at(binding.table).name);
        field.name.push_back(column.name);
        field.nameQuoted.assign(field.name.size(), true);
        field.type = column.type;
        if (column.sqlType) field.sqlType = c.model.types.intern(*column.sqlType);
        field.binding = binding;
        const auto ref = static_cast<ExprId>(m.expressions.size());
        m.expressions.push_back(std::move(field));
        projection.push_back({ref, {}});
      }
      ++next;
    }
    m.projections = std::move(projection);
  }
  void validateJsonOutputNames(const ModelSelect &m) {
    const bool path = m.sqlServerOutput->mode == SqlServerOutputMode::JsonPath;
    constexpr unsigned scalar = 1, nested = 2;
    std::map<std::pair<std::size_t, std::string>, std::size_t> edges;
    std::vector<unsigned> properties(1);
    for (const auto &projection : m.projections) {
      checkStop(c);
      const auto &expression = m.expressions.at(projection.expression);
      if (expression.kind == ExprKind::Star) continue;
      const auto property = !projection.alias.empty() ? projection.alias :
          expression.kind == ExprKind::Name && !expression.name.empty() ? expression.name.back() : std::string{};
      if (property.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "FOR JSON requires an alias for each unnamed select expression");
        continue;
      }
      if (!path) continue;
      if (property.front() == '.' || property.back() == '.' || property.find("..") != std::string::npos) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "invalid dotted property name in FOR JSON PATH");
        continue;
      }
      std::size_t parent = 0, begin = 0;
      bool conflict = false;
      while (true) {
        checkStop(c);
        const auto dot = property.find('.', begin);
        const auto [edge, inserted] = edges.try_emplace(
            {parent, property.substr(begin, dot == std::string::npos ? dot : dot - begin)}, properties.size());
        if (inserted) {
          if (properties.size() >= c.options.limits.nodes)
            limit("FOR JSON property path limit exceeded");
          properties.push_back(0);
        }
        parent = edge->second;
        if (dot == std::string::npos) {
          conflict |= properties[parent] != 0;
          properties[parent] |= scalar;
          break;
        }
        conflict |= (properties[parent] & scalar) != 0;
        properties[parent] |= nested;
        begin = dot + 1;
      }
      if (conflict)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "conflicting property name in FOR JSON PATH");
    }
  }
  void validateDerbyUpdatableCursor(const SelectStatement &syntax, const ModelSelect &query) {
    const auto &cursor = *query.derbyCursor;
    const auto features = inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
    const bool subquery = std::any_of(query.expressions.begin(), query.expressions.end(),
                                     [](const auto &expression) { return expression.query != 0; });
    const auto *source = query.tables.size() == 1 ? &query.tables.front() : nullptr;
    const auto *table = source ? source->definition.get() : nullptr;
    if (!source || source->query || source->name.empty() || (table && table->kindKnown && table->kind != ObjectKind::Table) ||
        query.valuesQuery || query.distinct || !query.orderBy.empty() ||
        !query.groupBy.empty() || !query.groupingSets.empty() || query.having || subquery ||
        (features && (features->aggregate || features->window || features->tableFunction))) {
      c.report(DiagnosticCode::InvalidQueryShape, cursor.origin,
               "Derby FOR UPDATE requires a simple SELECT over one base table");
      return;
    }
    if (!table || !table->complete) return;
    for (std::size_t i = 0; i < cursor.columns.size(); ++i) {
      checkStop(c);
      if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return columnEquals(column.name, cursor.columns[i]);
          }))
        c.report(DiagnosticCode::UnknownColumn, syntax.derbyCursor->columns[i].range,
                 "Derby FOR UPDATE column not found: " + cursor.columns[i]);
    }
  }
  void validateRowLockTargets(const SelectStatement &s, ModelSelect &m,
                              const Visible &visible, const std::shared_ptr<const Shape> &shape) {
    const bool postgres = c.dialect == Dialect::PostgreSQL;
    std::vector<bool> nullable(m.tables.size());
    if (postgres && m.from) {
      std::vector<std::pair<RelationId, bool>> pending{{m.from, false}};
      while (!pending.empty()) {
        checkStop(c);
        const auto [id, outer] = pending.back();
        pending.pop_back();
        const auto &relation = m.relations.at(id - 1);
        if (!relation.left && !relation.right)
          nullable.at(relation.table) = outer;
        else {
          pending.emplace_back(relation.left,
                               outer || relation.join == JoinKind::Right || relation.join == JoinKind::Full);
          pending.emplace_back(relation.right,
                               outer || relation.join == JoinKind::Left || relation.join == JoinKind::Full);
        }
      }
    }
    const auto knownNullableTable = [&](std::size_t i) {
      const auto &table = m.tables[i];
      return nullable[i] && !table.query && !table.postgresTableFunction && !table.postgresJsonTable &&
          table.definition && table.definition->kind == ObjectKind::Table;
    };
    std::set<std::size_t> lockedTables;
    for (std::size_t n = 0; n < s.rowLocks.size(); ++n) {
      const auto &lock = s.rowLocks[n];
      if (postgres && lock.targets.empty()) {
        for (std::size_t i = 0; i < m.tables.size(); ++i)
          if (knownNullableTable(i)) {
            c.report(DiagnosticCode::InvalidQueryShape, lock.origin,
                     "row locking cannot be applied to the nullable side of an outer join");
            break;
          }
      }
      for (std::size_t t = 0; t < lock.targets.size(); ++t) {
        checkStop(c);
        const auto &target = lock.targets[t];
        const auto &name = m.rowLocks[n].targets[t];
        const SourceRange origin{target.front().range.begin, target.back().range.end};
        if (c.dialect == Dialect::Oracle) {
          ModelExpression column;
          column.kind = ExprKind::Name;
          column.name = name;
          column.origin = origin;
          // A schema-qualified name can address a relation written without a
          // schema. Resolve that spelling when the FROM source identifies its schema.
          if (name.size() == 3) {
            const auto unqualifiedTable = std::find_if(m.tables.begin(), m.tables.end(), [&](const auto &table) {
              return table.alias.empty() && table.name.size() == 1 && relationEquals(table.name.front(), name[1]);
            });
            if (unqualifiedTable != m.tables.end()) {
              const auto &schema = unqualifiedTable->definition && !unqualifiedTable->definition->schema.empty()
                  ? unqualifiedTable->definition->schema : m.context.schema;
              if (schema.empty()) continue;
              if (relationEquals(schema, name.front()))
                column.name.erase(column.name.begin());
            }
          }
          bindName(m, column, visible, {}, shape);
          continue;
        }
        if (postgres && name.size() != 1) {
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "locking clauses require unqualified table names or aliases");
          continue;
        }
        if (c.dialect == Dialect::TiDB) {
          const auto present = std::any_of(m.tables.begin(), m.tables.end(), [&](const auto &table) {
            if (table.name.empty() || table.query) return false;
            return name.size() == 1
                ? (relationEquals(name.back(), table.name.back()) ||
                   (!table.alias.empty() && relationEquals(name.back(), table.alias)))
                : relationEquals(name.back(), table.name.back()) &&
                  (table.name.size() == 2 ? relationEquals(name.front(), table.name.front())
                                         : relationEquals(name.front(), m.context.database));
          });
          if (!present && catalog && catalog->tableLookupComplete(names, name) &&
              !catalog->findTable(names, name))
            c.report(DiagnosticCode::UnknownTable, origin, "TiDB lock target is absent from the current catalog");
          continue;
        }
        std::optional<std::size_t> match;
        for (std::size_t i = 0; i < m.tables.size(); ++i) {
          const auto &table = m.tables[i];
          if (table.pseudo) continue;
          const bool qualifiedBase = !postgres && name.size() == 2 && table.alias.empty() &&
              table.name.size() == 1 && relationEquals(name.back(), table.name.back()) &&
              (m.context.database.empty() || relationEquals(name.front(), m.context.database));
          if (!matchesTable(m, i, name) && !qualifiedBase) continue;
          if (match) {
            c.report(DiagnosticCode::InvalidQueryShape, origin, "ambiguous table in locking clause");
            break;
          }
          match = i;
        }
        if (!match) {
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "lock target must name a table or its alias in the current FROM/JOIN");
        } else if (!postgres && !lockedTables.insert(*match).second) {
          c.report(DiagnosticCode::InvalidQueryShape, origin, "table is locked more than once in the query block");
        } else if (postgres) {
          const auto &table = m.tables[*match];
          if ((table.query && !s.tables[*match].query) ||
              table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction || table.postgresJsonTable)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "explicit lock target cannot be a CTE or table function");
          else if (knownNullableTable(*match))
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "row locking cannot be applied to the nullable side of an outer join");
        }
      }
    }
  }
  using WildcardSlot = std::pair<std::size_t, std::size_t>;
  struct DorisWildcardColumns {
    std::set<WildcardSlot> excluded;
    std::map<WildcardSlot, const WildcardReplacement<std::string> *> replacements;
    bool complete = true;
  };
  DorisWildcardColumns dorisWildcardColumns(const ModelSelect &m, const ModelProjection &projection,
                                           std::shared_ptr<const Shape> joined, bool diagnose) {
    DorisWildcardColumns result;
    const Frame frame{&m, relationLeaves(m, m.from, [&] { checkStop(c); }), std::move(joined)};
    const auto resolve = [&](const std::vector<std::string> &name, SourceRange origin,
                             std::string_view feature) -> std::optional<WildcardSlot> {
      checkStop(c);
      ModelExpression reference;
      reference.name = name;
      const auto found = lookup(frame, reference);
      if (found.bindings.size() > 1) {
        if (diagnose)
          c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous " + std::string(feature) + ": " + name.back());
      } else if (!found.complete) {
        result.complete = false;
      } else if (found.bindings.empty()) {
        if (diagnose)
          c.report(DiagnosticCode::UnknownColumn, origin, std::string(feature) + " not found: " + name.back());
      } else {
        const auto &binding = found.bindings.front();
        return WildcardSlot{binding.table, binding.column};
      }
      return std::nullopt;
    };
    for (const auto &column : projection.excludedColumns)
      if (const auto slot = resolve(column.name, column.origin, "wildcard exclusion column"))
        result.excluded.insert(*slot);
    std::set<std::string> targets;
    for (const auto &replacement : projection.replacements) {
      if (!targets.insert(asciiUpper(replacement.target)).second) {
        if (diagnose)
          c.report(DiagnosticCode::InvalidQueryShape, replacement.targetOrigin,
                   "replacement target is used more than once: " + replacement.target);
        continue;
      }
      if (const auto slot = resolve({replacement.target}, replacement.targetOrigin, "wildcard replacement target")) {
        if (result.excluded.count(*slot)) {
          if (diagnose)
            c.report(DiagnosticCode::InvalidQueryShape, replacement.targetOrigin,
                     "cannot replace a column removed by EXCEPT: " + replacement.target);
        } else {
          result.replacements.emplace(*slot, &replacement);
        }
      }
    }
    return result;
  }
  ModelProjection lowerProjection(const Projection &p, const std::unordered_map<ExprId, ExprId> &ids) {
    ModelProjection projection{ids.at(p.expression), {}};
    for (const auto &alias : p.trinoWildcardAliases) {
      auto name = identifier(c, alias);
      projection.trinoWildcardAliases.push_back(alias.quoted ? std::move(name) : asciiUpper(name));
    }
    for (const auto &column : p.excludedColumns)
      projection.excludedColumns.push_back({qualified(c, column),
                                            {column.front().range.begin, column.back().range.end}});
    for (const auto &replacement : p.replacements) {
      auto target = c.options.extension == SqlExtension::DuckDb
          ? c.ast.identifier(replacement.target.identifier) : identifier(c, replacement.target);
      projection.replacements.push_back({ids.at(replacement.expression), std::move(target),
                                         replacement.targetOrigin});
    }
    for (const auto &rename : p.renames)
      projection.renames.push_back({qualified(c, rename.source),
          c.ast.identifier(rename.target.identifier), rename.origin});
    return projection;
  }
  struct DuckDbFieldName {
    std::string source;
    bool replaced;
  };
  bool appendDuckDbWildcard(const ModelSelect &query, const ModelProjection &projection,
                            const Shape &joined, const std::vector<std::string> &prefix,
                            TableDefinition &result, bool diagnose, bool returning = false,
                            std::vector<DuckDbFieldName> *fieldNames = nullptr) {
    Visible scope;
    if (returning && query.targetTable) scope.push_back(*query.targetTable);
    else if (query.from) scope = relationLeaves(query, query.from, [&] { checkStop(c); });
    if (!prefix.empty())
      scope.erase(std::remove_if(scope.begin(), scope.end(), [&](auto id) {
        return !matchesTable(query, id, prefix);
      }), scope.end());
    const auto &star = query.expressions.at(projection.expression);
    if (scope.empty() || (!prefix.empty() && scope.size() > 1)) {
      result.complete = result.arityKnown = false;
      if (diagnose && prefix.empty())
        c.report(DiagnosticCode::InvalidQueryShape, star.origin, "DuckDB wildcard requires a FROM relation");
      else if (diagnose && scope.size() > 1)
        c.report(DiagnosticCode::AmbiguousColumn, star.origin, "ambiguous DuckDB wildcard relation");
      return false;
    }

    using Address = std::vector<std::string>;
    const auto canonicalAddress = [](Address address) {
      for (auto &part : address) part = asciiUpper(part);
      return address;
    };
    std::map<Address, bool> excluded;
    for (const auto &name : projection.excludedColumns)
      excluded.emplace(canonicalAddress(name.name), false);
    std::map<Address, const std::string *> renamed;
    for (const auto &rename : projection.renames)
      renamed.emplace(canonicalAddress(rename.source), &rename.target);
    std::map<std::string, std::pair<const WildcardReplacement<std::string> *, bool>> replaced;
    for (const auto &replacement : projection.replacements)
      replaced.emplace(asciiUpper(replacement.target), std::make_pair(&replacement, false));

    std::map<WildcardSlot, std::size_t> coalesced;
    if (prefix.empty() && !returning)
      for (std::size_t i = 0; i < joined.columns.size(); ++i) {
        const auto &bindings = joined.columns[i].bindings;
        if (bindings.size() > 1)
          for (const auto &binding : bindings) coalesced.emplace(WildcardSlot{binding.table, binding.column}, i);
      }
    std::set<std::size_t> emittedUsingKeys;
    bool complete = returning || !prefix.empty() || joined.complete;
    bool widthKnown = returning || !prefix.empty() || joined.arityKnown;

    std::optional<std::set<WildcardSlot>> grouped;
    if (diagnose && !fieldNames && scope.size() == 1 && !projection.replacements.empty() &&
        !query.groupByAll && query.groupingSets.empty()) {
      const auto features = inspectQueryFeatures(query, c.dialect,
          std::min<std::size_t>(c.options.limits.nodes, 250000) * 4, c.options.shouldStop);
      if (features && (features->aggregate || !query.groupBy.empty() || query.having)) {
        grouped.emplace();
        for (const auto id : query.groupBy) {
          const auto &key = query.expressions.at(id);
          if (!key.binding || key.binding->scope != query.id) {
            grouped.reset();
            break;
          }
          grouped->emplace(key.binding->table, key.binding->column);
        }
      }
    }
    std::optional<std::string> ungrouped;

    for (const auto id : scope) {
      checkStop(c);
      const auto &table = query.tables.at(id);
      if (!table.definition) {
        complete = widthKnown = false;
        continue;
      }
      const auto &definition = *table.definition;
      complete &= definition.complete;
      widthKnown &= definition.arityKnown;
      chargeColumns(definition.columns.size());
      auto path = table.alias.empty() ? table.name : Address{table.alias};
      if (table.alias.empty()) {
        if (path.size() == 1 && !definition.schema.empty()) path.insert(path.begin(), definition.schema);
        if (path.size() == 2 && !definition.database.empty()) path.insert(path.begin(), definition.database);
      }
      const auto qualifier = canonicalAddress(std::move(path));
      const auto find = [&](auto &map, const std::string &column) {
        if (map.empty()) return map.end();
        Address address{column};
        auto entry = map.find(address);
        for (auto part = qualifier.rbegin(); entry == map.end() && part != qualifier.rend(); ++part) {
          address.insert(address.begin(), *part);
          entry = map.find(address);
        }
        return entry;
      };
      for (std::size_t index = 0; index < definition.columns.size(); ++index) {
        checkStop(c);
        const auto &column = definition.columns[index];
        const auto name = asciiUpper(column.name);
        if (const auto omit = find(excluded, name); omit != excluded.end()) {
          omit->second = true;
          continue;
        }
        const WildcardSlot slot{id, index};
        const auto usingKey = coalesced.find(slot);
        if (usingKey != coalesced.end() && !emittedUsingKeys.insert(usingKey->second).second) continue;
        const auto replacement = replaced.find(name);
        if (replacement != replaced.end()) {
          auto &[item, used] = replacement->second;
          if (used) continue;
          used = true;
          result.columns.push_back({item->target, query.expressions.at(item->expression).type});
          if (fieldNames) fieldNames->push_back({column.name, true});
        } else {
          auto field = column;
          if (usingKey != coalesced.end())
            field = {joined.columns[usingKey->second].name, joined.columns[usingKey->second].type};
          else if (prefix.empty() && scope.size() > 1) {
            field.sqlType.reset(); // A nullable join side can change the field's catalog nullability.
            field.nonNullKnown = false;
          }
          if (fieldNames) fieldNames->push_back({field.name, false});
          if (const auto rename = find(renamed, name); rename != renamed.end()) field.name = *rename->second;
          if (grouped && !ungrouped && !grouped->count(slot)) ungrouped = column.name;
          result.columns.push_back(std::move(field));
        }
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      }
    }
    result.complete &= complete;
    result.arityKnown &= widthKnown;
    if (diagnose && complete) {
      for (const auto &name : projection.excludedColumns)
        if (!excluded.at(canonicalAddress(name.name)))
          c.report(DiagnosticCode::UnknownColumn, name.origin,
                   "DuckDB wildcard exclusion column not found: " + name.name.back());
      for (const auto &[name, replacement] : replaced) {
        (void)name;
        if (!replacement.second)
          c.report(DiagnosticCode::UnknownColumn, replacement.first->targetOrigin,
                   "DuckDB wildcard replacement target not found: " + replacement.first->target);
      }
      if (ungrouped)
        c.report(DiagnosticCode::InvalidQueryShape, star.origin,
                 "column must appear in GROUP BY or be aggregated: " + *ungrouped);
    }
    return complete;
  }
  bool sameDuckDbSelector(const ModelSelect &query, ExprId left, ExprId right) {
    const auto &a = *query.expressions.at(left).duckDbColumns;
    const auto &b = *query.expressions.at(right).duckDbColumns;
    if (a.kind != b.kind || a.literals.size() != b.literals.size()) return false;
    if (a.kind == DuckDbColumnSelectionKind::Lambda) return false;
    if (a.kind == DuckDbColumnSelectionKind::Computed) {
      const auto first = duckDbComputedPattern(query, query.expressions.at(left).operands.front());
      const auto second = duckDbComputedPattern(query, query.expressions.at(right).operands.front());
      return !first || !second || *first == *second;
    }
    if (!a.wildcard)
      return std::equal(a.literals.begin(), a.literals.end(), b.literals.begin(),
                        [](const auto &x, const auto &y) { return x.value == y.value; });
    if (a.qualifierSpelling != b.qualifierSpelling)
      return false;
    const auto excluded = [](const ModelProjection &wildcard) {
      std::set<std::vector<std::string>> names;
      for (const auto &item : wildcard.excludedColumns) names.insert(item.name);
      return names;
    };
    if (excluded(*a.wildcard) != excluded(*b.wildcard) ||
        a.wildcard->renames.size() != b.wildcard->renames.size() ||
        a.wildcard->replacements.size() != b.wildcard->replacements.size())
      return false;
    const auto renamed = [](const ModelProjection &wildcard) {
      std::map<std::vector<std::string>, std::string> aliases;
      for (const auto &item : wildcard.renames) aliases.emplace(item.source, item.target);
      return aliases;
    };
    if (renamed(*a.wildcard) != renamed(*b.wildcard)) return false;
    const auto targets = [](const ModelProjection &wildcard) {
      std::set<std::string> fields;
      for (const auto &item : wildcard.replacements) fields.insert(item.target);
      return fields;
    };
    return targets(*a.wildcard) == targets(*b.wildcard);
  }
  // RE2 is the native engine. Evaluate only flat literal alternatives locally.
  // Unknown constructs retain their source pattern and an unresolved shape.
  struct DuckDbLiteralRegex {
    bool prefix = false, suffix = false, insensitive = false;
    std::vector<std::string> alternatives;
    bool matches(std::string_view field) const {
      const auto folded = insensitive ? asciiUpper(field) : std::string{};
      if (insensitive) field = folded;
      return std::any_of(alternatives.begin(), alternatives.end(), [&](const auto &literal) {
        if (prefix && suffix) return field == literal;
        if (prefix) return field.substr(0, literal.size()) == literal;
        if (suffix) return field.size() >= literal.size() && field.substr(field.size() - literal.size()) == literal;
        return field.find(literal) != std::string_view::npos;
      });
    }
  };
  std::optional<DuckDbLiteralRegex> duckDbLiteralRegex(std::string_view pattern) {
    if (pattern.size() > 256 || std::any_of(pattern.begin(), pattern.end(), [](unsigned char ch) { return ch >= 128; }))
      return {};
    DuckDbLiteralRegex result;
    if (pattern.substr(0, 4) == "(?i)") {
      result.insensitive = true;
      pattern.remove_prefix(4);
    }
    if (!pattern.empty() && pattern.front() == '^') {
      result.prefix = true;
      pattern.remove_prefix(1);
    }
    if (!pattern.empty() && pattern.back() == '$') {
      result.suffix = true;
      pattern.remove_suffix(1);
    }
    if ((!result.prefix || !result.suffix) && (pattern == ".*" || pattern == "(.*)")) {
      result.prefix = result.suffix = false;
      result.alternatives.emplace_back();
      return result;
    }
    const bool grouped = pattern.size() >= 2 && pattern.front() == '(' && pattern.back() == ')';
    if (grouped) {
      pattern.remove_prefix(1);
      pattern.remove_suffix(1);
    }
    constexpr std::string_view operators = "\\.^$*+?{}[]()";
    while (true) {
      const auto split = pattern.find('|');
      const auto literal = pattern.substr(0, split);
      if (literal.find_first_of(operators) != std::string_view::npos ||
          (!grouped && split != std::string_view::npos && (result.prefix || result.suffix)))
        return {};
      result.alternatives.emplace_back(result.insensitive ? asciiUpper(literal) : std::string(literal));
      if (split == std::string_view::npos) break;
      pattern.remove_prefix(split + 1);
    }
    return result;
  }
  std::optional<std::string> duckDbComputedPattern(const ModelSelect &query, ExprId id, std::size_t depth = 0) {
    if (depth == 24) return {};
    const auto &e = query.expressions.at(id);
    const auto fold = [&](ExprId child) { return duckDbComputedPattern(query, child, depth + 1); };
    if (e.kind == ExprKind::String && e.value.size() <= 256) return e.value;
    if (e.kind == ExprKind::Binary && e.value == "CONCAT" && e.operands.size() == 2) {
      auto left = fold(e.operands.front());
      const auto right = fold(e.operands.back());
      if (left && right && left->size() + right->size() <= 256) {
        *left += *right;
        return left;
      }
    } else if (e.kind == ExprKind::Call && e.name.size() == 1 && !e.nameQuoted.front() && e.operands.size() == 1 &&
               (asciiUpper(e.name.front()) == "UPPER" || asciiUpper(e.name.front()) == "LOWER")) {
      auto value = fold(e.operands.front());
      if (value && std::none_of(value->begin(), value->end(), [](unsigned char ch) { return ch >= 128; })) {
        if (asciiUpper(e.name.front()) == "UPPER") return asciiUpper(*value);
        for (auto &ch : *value)
          if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
        return value;
      }
    }
    return {};
  }
  TableDefinition expandDuckDbColumns(const ModelSelect &query, ExprId id, bool returning,
                                      std::vector<DuckDbFieldName> &names) {
    const auto &expression = query.expressions.at(id);
    const auto &selector = *expression.duckDbColumns;
    using Kind = DuckDbColumnSelectionKind;
    TableDefinition result;
    std::optional<std::string> computed;
    const DuckDbColumnLiteral *literal = selector.kind == Kind::Regex ? &selector.literals.front() : nullptr;
    SourceRange patternRange = literal ? literal->origin : expression.origin;
    if (selector.kind == Kind::Lambda && !query.from && !(returning && query.targetTable)) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS requires a FROM relation");
      result.arityKnown = result.complete = false;
      return result;
    }
    if (selector.kind == Kind::Computed) {
      const auto id = expression.operands.front();
      const auto &argument = query.expressions.at(id);
      patternRange = argument.origin;
      std::vector<ExprId> work{id};
      while (!work.empty()) {
        const auto child = work.back();
        work.pop_back();
        checkStop(c);
        const auto &part = query.expressions.at(child);
        if (part.kind == ExprKind::Name || part.query) {
          c.report(DiagnosticCode::InvalidQueryShape, part.origin,
                   "DuckDB COLUMNS selector cannot capture query columns or subqueries");
          break;
        }
        work.insert(work.end(), part.operands.begin(), part.operands.end());
      }
      if (argument.kind == ExprKind::Null || argument.kind == ExprKind::Number ||
          argument.kind == ExprKind::BinaryLiteral || argument.kind == ExprKind::Boolean)
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 "DuckDB COLUMNS selector expects a text pattern or a list of column names");
      computed = duckDbComputedPattern(query, id);
    }
    const bool dynamic = literal || selector.kind == Kind::Computed;
    const auto pattern = literal ? duckDbLiteralRegex(literal->value) :
        computed ? duckDbLiteralRegex(*computed) : std::optional<DuckDbLiteralRegex>{};
    if (dynamic && !pattern) {
      if (!query.from && !(returning && query.targetTable))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS requires a FROM relation");
      result.arityKnown = result.complete = false;
      return result;
    }
    if (selector.kind == Kind::Names && selector.literals.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS needs a nonempty list of names");
      result.arityKnown = result.complete = false;
      return result;
    }
    auto prefix = selector.wildcard ? query.expressions.at(selector.wildcard->expression).name :
                                     std::vector<std::string>{};
    if (!prefix.empty()) prefix.pop_back();
    const auto &joined = *queryShapes.at(query.id);
    const ModelProjection allColumns{id, {}};
    const auto &wildcard = selector.wildcard ? *selector.wildcard : allColumns;
    appendDuckDbWildcard(query, wildcard, joined, prefix, result, true, returning, &names);
    if (selector.kind == Kind::Lambda) {
      const auto resolve = [&](const ColumnDefinition &column, std::size_t index) {
        return duckDbColumnLambdaMatches(query, expression.operands.front(), column.name, index + 1,
                                         duckDbColumnEvaluationBudget);
      };
      std::vector<ColumnDefinition> selected;
      std::vector<DuckDbFieldName> selectedNames;
      if (result.complete && result.arityKnown) {
        for (std::size_t i = 0; i < result.columns.size(); ++i) {
          checkStop(c);
          const auto matches = resolve(result.columns[i], i);
          if (!matches) {
            result.arityKnown = result.complete = false;
            break;
          }
          if (!*matches) continue;
          selected.push_back(std::move(result.columns[i]));
          selectedNames.push_back(std::move(names[i]));
        }
        if (result.complete && selected.empty())
          c.report(DiagnosticCode::UnknownColumn, expression.origin, "no DuckDB source columns match the COLUMNS lambda");
      } else {
        result.arityKnown = result.complete = false;
      }
      if (!result.complete) {
        selected.clear();
        selectedNames.clear();
      }
      result.columns = std::move(selected);
      names = std::move(selectedNames);
      return result;
    }
    if (selector.kind == Kind::Names || pattern) {
      if (pattern && pattern->insensitive && std::any_of(result.columns.begin(), result.columns.end(), [](const auto &col) {
            return std::any_of(col.name.begin(), col.name.end(), [](unsigned char ch) { return ch >= 128; });
          })) {
        names.clear();
        result.columns.clear();
        result.arityKnown = result.complete = false;
        return result;
      }
      std::map<std::string, bool> requested;
      if (!pattern)
        for (const auto &literal : selector.literals) requested.emplace(asciiUpper(literal.value), false);
      std::vector<ColumnDefinition> selected;
      std::vector<DuckDbFieldName> selectedNames;
      for (std::size_t i = 0; i < result.columns.size(); ++i) {
        checkStop(c);
        const auto found = requested.find(asciiUpper(result.columns[i].name));
        if (pattern ? !pattern->matches(result.columns[i].name) : found == requested.end()) continue;
        if (!pattern) found->second = true;
        selected.push_back(std::move(result.columns[i]));
        selectedNames.push_back(std::move(names[i]));
      }
      if (pattern && result.complete && selected.empty())
        c.report(DiagnosticCode::UnknownColumn, patternRange,
                 "no DuckDB source columns match the COLUMNS pattern");
      if (!pattern && result.complete)
        for (const auto &literal : selector.literals)
          if (!requested.at(asciiUpper(literal.value)))
            c.report(DiagnosticCode::UnknownColumn, literal.origin,
                     "DuckDB COLUMNS selected a name absent from FROM: " + literal.value);
      result.columns = std::move(selected);
      names = std::move(selectedNames);
    }
    return result;
  }
  void prepareDuckDbColumns(ModelSelect &query) {
    if (std::none_of(query.expressions.begin(), query.expressions.end(), [](const auto &e) { return bool(e.duckDbColumns); }))
      return;
    constexpr auto incompatible = std::numeric_limits<ExprId>::max();
    std::vector<ExprId> selectors(query.expressions.size());
    std::vector<bool> allowed(query.expressions.size());
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      if ((id & 127u) == 0) checkStop(c);
      const auto &e = query.expressions[id];
      auto &selected = selectors[id];
      if (e.duckDbColumns) {
        selected = id;
        continue;
      }
      for (const auto child : e.operands) {
        const auto candidate = selectors[child];
        if (candidate && e.kind == ExprKind::Call && e.name.size() == 1 &&
            !e.nameQuoted.front() && asciiUpper(e.name.front()) == "UNPACK") {
          c.report(DiagnosticCode::UnsupportedSyntax, e.origin,
                   "DuckDB UNPACK requires variadic column-expansion semantics");
          selected = incompatible;
          break;
        }
        if (!candidate || selected == incompatible) continue;
        if (!selected || candidate == selected || candidate == incompatible) selected = candidate;
        else if (!sameDuckDbSelector(query, selected, candidate)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "all DuckDB COLUMNS selectors in one expression must match");
          selected = incompatible;
        }
      }
    }
    const auto prepare = [&](ModelProjection &projection, bool returning) {
      const auto root = projection.expression;
      const auto id = selectors[root];
      if (!id) return;
      allowed[root] = true;
      if (id == incompatible) return;
      std::vector<DuckDbFieldName> sourceNames;
      auto result = expandDuckDbColumns(query, id, returning, sourceNames);
      const auto &rootExpression = query.expressions[root];
      // Only an explicit alias overrides each expanded field's native label.
      const auto alias = projection.implicitAlias ? std::string_view{} : std::string_view(projection.alias);
      const auto form = query.expressions[id].duckDbColumns->kind;
      const bool pattern = form == DuckDbColumnSelectionKind::Regex || form == DuckDbColumnSelectionKind::Computed;
      if (!pattern && alias.find('\\') != std::string_view::npos) {
        for (std::size_t i = 0; i < alias.size(); ++i) {
          if (alias[i] != '\\') continue;
          if (++i == alias.size() || (alias[i] != '\\' && alias[i] != '0')) {
            c.report(DiagnosticCode::InvalidQueryShape, rootExpression.origin,
                     "DuckDB COLUMNS aliases without a regular expression only allow \\\\ and \\0 escapes");
            result.complete = false;
            break;
          }
        }
      }
      for (std::size_t i = 0; i < result.columns.size(); ++i) {
        checkStop(c);
        auto &column = result.columns[i];
        const auto &source = sourceNames[i];
        if (pattern && alias.find('\\') != std::string_view::npos) {
          column.name.clear();
          result.complete = false;
        } else if (!alias.empty()) {
          column.name.clear();
          const auto append = [&](std::string_view text) {
            if (text.size() > c.options.limits.sourceBytes - duckDbGeneratedNameBytes)
              limit("DuckDB COLUMNS generated alias budget exceeded");
            duckDbGeneratedNameBytes += text.size();
            column.name += text;
          };
          for (std::size_t p = 0; p < alias.size(); ++p) {
            if (alias[p] == '\\' && p + 1 < alias.size()) {
              const auto escape = alias[++p];
              if (escape == '0') append(source.replaced ? std::string_view{"\\0"} : source.source);
              else append(alias.substr(p, 1));
            } else {
              append(alias.substr(p, 1));
            }
          }
        } else if (root != id) {
          if (source.replaced) {
            column.name.clear();
            result.complete = false;
          } else {
            column.name = source.source;
          }
        }
        if (root != id) {
          column.type = rootExpression.kind == ExprKind::Cast || rootExpression.kind == ExprKind::IsNull
              ? rootExpression.type : ValueType::Unknown;
          column.sqlType.reset();
          column.nonNullKnown = false;
        }
      }
      projection.duckDbExpanded = std::make_shared<const TableDefinition>(std::move(result));
    };
    for (auto &projection : query.projections) prepare(projection, false);
    for (auto &projection : query.returning) prepare(projection, true);
    const auto clause = [&](ExprId root) {
      const auto id = selectors[root];
      if (!id) return;
      allowed[root] = true;
      if (id == incompatible) return;
      std::vector<DuckDbFieldName> names;
      const auto result = expandDuckDbColumns(query, id, false, names);
      if (result.complete && result.columns.empty() &&
          query.expressions[id].duckDbColumns->kind != DuckDbColumnSelectionKind::Lambda)
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions[id].origin,
                 "DuckDB COLUMNS expanded to no columns in this clause");
    };
    if (query.kind == StatementKind::Select) {
      clause(query.where);
      for (const auto id : query.distinctOn) clause(id);
      for (const auto &item : query.orderBy) clause(item.expression);
    }
    for (std::size_t i = query.expressions.size(); i > 1; --i) {
      const auto id = i - 1;
      if (!selectors[id]) continue;
      checkStop(c);
      const auto &expression = query.expressions[id];
      if (allowed[id] && !expression.duckDbColumns)
        for (const auto child : expression.operands) allowed[child] = true;
      else if (!allowed[id] && expression.duckDbColumns)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS is unavailable in this clause");
    }
  }
  TableDefinition output(const ModelSelect &m, bool diagnoseExclusions = false) {
    TableDefinition result;
    if (m.googleSqlValueTable && !m.setOperation && m.googleSqlValueTable->syntax.mode == GoogleSqlSelectAs::Value) {
      auto type = googleSqlEarlyValueType(m);
      if (type.structured && !type.arrayDimensions) {
        chargeColumns(type.structured->fields.size());
        for (std::size_t i = 0; i < type.structured->fields.size(); ++i) {
          const auto &field = type.structured->fields[i];
          result.columns.push_back({type.structured->names[i], valueCategory(field), std::make_shared<const SqlType>(field)});
        }
      } else {
        chargeColumns(1);
        result.arityKnown = result.complete = type.family != TypeFamily::Unknown || type.arrayDimensions ||
            !type.opaqueName.empty();
        result.columns.push_back({{}, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
      }
      return result;
    }
    if (m.h2Explain) {
      chargeColumns(1);
      auto type = catalogTypeFromText(Dialect::H2, "CHARACTER VARYING").value_or(SqlType{});
      result.columns.push_back({"PLAN", ValueType::String, std::make_shared<const SqlType>(std::move(type))});
      return result;
    }
    if (m.cockroachExplain) {
      const auto &explain = *m.cockroachExplain;
      if (explain.mode == CockroachExplainMode::DistSql && !explain.analyze && !explain.has(CockroachExplainFlag::Json)) {
        // Versions and session settings can select either a text plan or
        // the legacy two-column distributed diagram result.
        result.arityKnown = result.complete = false;
        return result;
      }
      chargeColumns(1);
      result.columns.push_back({"info", ValueType::String});
      return result;
    }
    if (m.postgresExplain) {
      auto format = PgExplainFormat::Text;
      for (const auto &option : m.postgresExplain->options)
        if (option.kind == PgExplainOptionKind::Format)
          if (const auto *selected = std::get_if<PgExplainFormat>(&option.value))
            format = *selected;
      const auto type = format == PgExplainFormat::Json ? "json" : format == PgExplainFormat::Xml ? "xml" : "text";
      auto sql = catalogTypeFromText(Dialect::PostgreSQL, type).value_or(SqlType{});
      chargeColumns(1);
      result.columns.push_back({"QUERY PLAN", valueCategory(sql),
                                std::make_shared<const SqlType>(std::move(sql))});
      return result;
    }
    if (m.sqlServerOutput && m.sqlServerOutput->mode != SqlServerOutputMode::Browse) {
      chargeColumns(1);
      auto type = sqlServerSerializedType(*m.sqlServerOutput);
      const auto category = valueCategory(type);
      result.columns.push_back({{}, category, std::make_shared<const SqlType>(std::move(type))});
      result.complete = false;
      return result;
    }
    const bool returning=m.kind!=StatementKind::Select;
    const auto &fields=returning?m.returning:m.projections;
    SourceRange lastExcludedStar;
    std::unordered_set<std::string> questDbOutputNames;
    std::unordered_map<std::string, std::size_t> questDbOutputSuffixes;
    const auto addQuestDbName = [&](std::string &name, bool star, bool explicitAlias, SourceRange origin) {
      if (c.dialect != Dialect::QuestDb || name.empty()) return;
      const auto key = asciiUpper(name);
      if (questDbOutputNames.insert(key).second) return;
      if (explicitAlias) {
        if (diagnoseExclusions)
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate QuestDB output alias: " + name);
        return;
      }
      const auto base = name + (star ? "" : "_");
      auto &suffix = questDbOutputSuffixes.try_emplace(asciiUpper(base), star ? 1 : 2).first->second;
      do {
        checkStop(c);
        name = base + std::to_string(suffix++);
      } while (!questDbOutputNames.insert(asciiUpper(name)).second);
    };
    for (const auto &p : fields) {
      const auto &e = m.expressions[p.expression];
      if (p.compositeFields) {
        const auto &shape = *p.compositeFields;
        chargeColumns(shape.columns.size());
        result.columns.insert(result.columns.end(), shape.columns.begin(), shape.columns.end());
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
        result.complete &= shape.complete;
        result.arityKnown &= shape.arityKnown;
      } else if (p.duckDbExpanded) {
        const auto &expansion = *p.duckDbExpanded;
        chargeColumns(expansion.columns.size());
        result.columns.insert(result.columns.end(), expansion.columns.begin(), expansion.columns.end());
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
        result.complete &= expansion.complete;
        result.arityKnown &= expansion.arityKnown;
        if (diagnoseExclusions && expansion.arityKnown) lastExcludedStar = e.origin;
      } else if (e.kind == ExprKind::Star && e.localRecordMember) {
        if (e.localRecord) {
          const auto &columns = e.localRecord->columns;
          chargeColumns(columns.size());
          result.columns.insert(result.columns.end(), columns.begin(), columns.end());
        }
        result.complete &= e.localRecord && e.localRecord->complete;
        result.arityKnown &= e.localRecord && e.localRecord->arityKnown;
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      } else if (e.kind == ExprKind::Star) {
        const auto firstColumn = result.columns.size();
        bool completeStar = true, foundTable = false;
        std::vector<std::string> prefix = e.name;
        if (!prefix.empty())
          prefix.pop_back();
        auto joined = queryShapes.at(m.id);
        if (prefix.empty() && m.postgresReturning && m.kind == StatementKind::Merge && m.targetTable) {
          auto sourceFirst = relationLeaves(m, m.sourceFrom, [&] { checkStop(c); });
          sourceFirst.push_back(*m.targetTable);
          joined = shapeForTables(m, sourceFirst);
        }
        if (c.options.extension == SqlExtension::DuckDb && !returning) {
          if (appendDuckDbWildcard(m, p, *joined, prefix, result, diagnoseExclusions) && diagnoseExclusions)
            lastExcludedStar = e.origin;
          continue;
        }
        const bool doris = isDorisGrammar(c.options.extension) &&
                          (!p.excludedColumns.empty() || !p.replacements.empty());
        auto modifiers = doris ? dorisWildcardColumns(m, p, joined, diagnoseExclusions) : DorisWildcardColumns{};
        const auto omittedSlot = [&](std::size_t table, std::size_t column) {
          return !modifiers.excluded.empty() && modifiers.excluded.count({table, column});
        };
        const auto replaceSlot = [&](std::size_t table, std::size_t column) {
          if (modifiers.replacements.empty()) return;
          const auto replacement = modifiers.replacements.find({table, column});
          if (replacement == modifiers.replacements.end()) return;
          const auto &value = m.expressions.at(replacement->second->expression);
          result.columns.back() = {replacement->second->target, value.type};
          modifiers.replacements.erase(replacement);
        };
        result.complete &= modifiers.complete;
        result.arityKnown &= modifiers.complete;
        if (prefix.empty()) {
          chargeColumns(joined->columns.size());
          for (const auto &col : joined->columns) {
            if (col.hidden) continue;
            if (!col.bindings.empty() &&
                omittedSlot(col.bindings.front().table, col.bindings.front().column)) continue;
            result.columns.push_back({col.name,col.type});
            addQuestDbName(result.columns.back().name, true, false, e.origin);
            if ((returning || c.dialect == Dialect::QuestDb || c.dialect == Dialect::Teradata || c.options.extension == SqlExtension::Athena ||
                 c.options.extension == SqlExtension::SapAse ||
                 c.options.extension == SqlExtension::Yellowbrick || (c.dialect == Dialect::SQLServer && m.tables.size() == 1)) && col.bindings.size() == 1) {
              const auto &binding=col.bindings.front();
              const auto &definition=m.tables.at(binding.table).definition;
              if (definition && binding.column<definition->columns.size())
                result.columns.back().sqlType=definition->columns[binding.column].sqlType;
            }
            if (!col.bindings.empty())
              replaceSlot(col.bindings.front().table, col.bindings.front().column);
          }
          result.complete &= joined->complete;
          result.arityKnown &= joined->arityKnown;
          completeStar = joined->complete;
          foundTable = !m.tables.empty();
        } else
          for (std::size_t i = 0; i < m.tables.size(); ++i) {
            if (!matchesTable(m, i, prefix, e.informixLocation.get()))
              continue;
            const auto &t = m.tables[i];
            if (prefix.empty() && m.firebirdReturning && t.rowVersion) continue;
            foundTable = true;
            if (!t.definition) {
              result.complete = false;
              result.arityKnown = false;
              completeStar = false;
              continue;
            }
            chargeColumns(t.definition->columns.size());
            const bool absent = t.rowVersion && dmlRowVersionMayBeMissing(m, *t.rowVersion);
            for (std::size_t col = 0; col < t.definition->columns.size(); ++col) {
              if (t.definition->columns[col].hidden || omittedSlot(i, col) ||
                  (t.googleSqlUnnest && t.googleSqlUnnest->offsetColumn == col)) continue;
              result.columns.push_back(t.definition->columns[col]);
              addQuestDbName(result.columns.back().name, true, false, e.origin);
              if (absent) {
                auto &field = result.columns.back();
                field.nonNullKnown = false;
                if (field.sqlType) {
                  auto type = *field.sqlType;
                  type.nullability = Nullability::Nullable;
                  field.sqlType = std::make_shared<const SqlType>(std::move(type));
                }
              }
              replaceSlot(i, col);
            }
            result.complete &= t.definition->complete;
            result.arityKnown &= t.definition->arityKnown;
            completeStar &= t.definition->complete;
          }
        if (doris) {
          if (diagnoseExclusions && completeStar && foundTable) {
            if (result.columns.size() == firstColumn)
              c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard exclusions leave no columns to expand");
            for (const auto &[slot, unused] : modifiers.replacements) {
              (void)slot;
              c.report(DiagnosticCode::InvalidQueryShape, unused->targetOrigin,
                       "replacement target is outside this wildcard: " + unused->target);
            }
          }
        } else if (!p.excludedColumns.empty()) {
          const bool starRocks = c.options.extension == SqlExtension::StarRocks;
          const auto columnKey = [&](const auto &name) { return starRocks ? asciiUpper(name) : name; };
          std::unordered_map<std::string, bool> excluded;
          for (const auto &column : p.excludedColumns) excluded.try_emplace(columnKey(column.name.back()), false);
          const auto first = result.columns.begin() + firstColumn;
          const auto last = std::remove_if(first, result.columns.end(), [&](const auto &column) {
            checkStop(c);
            const auto entry = excluded.find(columnKey(column.name));
            if (entry == excluded.end()) return false;
            entry->second = true;
            return true;
          });
          result.columns.erase(last, result.columns.end());
          if (diagnoseExclusions && completeStar && foundTable) {
            if (starRocks) {
              if (result.columns.size() == firstColumn)
                c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard exclusions leave no columns to expand");
            } else {
              lastExcludedStar = e.origin;
            }
            if (starRocks)
              for (const auto &column : p.excludedColumns)
                if (!excluded.at(columnKey(column.name.back())))
                  c.report(DiagnosticCode::UnknownColumn, column.origin,
                           "wildcard exclusion column not found: " + column.name.back());
          }
        }
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      } else {
        if (result.columns.size() >= c.options.limits.columnsPerQuery)
          limit("derived output column count limit exceeded");
        chargeColumns(1);
        std::string name = p.alias;
        if (name.empty() && (e.kind == ExprKind::Name || e.kind == ExprKind::PostgresCompositeField ||
                            e.kind == ExprKind::TrinoRowField)) {
          name = e.name.back();
          if (c.dialect == Dialect::SQLite && e.binding && e.binding->scope == m.id) {
            const auto &table = m.tables.at(e.binding->table);
            if (table.sqliteJsonWalk) name = table.definition->columns.at(e.binding->column).name;
          }
        }
        if (name.empty() && e.kind == ExprKind::OracleSequenceValue) name = e.value;
        if (name.empty() && e.kind == ExprKind::VitessSequenceValue) name = "nextval";
        if (name.empty() && e.kind == ExprKind::PostgresSubstring) name = "substring";
        if (name.empty() && e.kind == ExprKind::SqlTrim && c.dialect == Dialect::PostgreSQL &&
            c.options.extension == SqlExtension::None)
          name = e.value == "LEADING" ? "ltrim" : e.value == "TRAILING" ? "rtrim" : "btrim";
        if (name.empty() && e.kind == ExprKind::MergeAction && m.postgresReturning)
          name = "merge_action";
        if (name.empty() && c.dialect == Dialect::PostgreSQL && e.kind == ExprKind::Call && !e.name.empty())
          name = e.name.back();
        if (name.empty())
          result.complete = false;
        addQuestDbName(name, false, !p.alias.empty(), e.origin);
        auto sqlType = e.sqlType ? std::make_shared<const SqlType>(c.model.types.get(e.sqlType)) : nullptr;
        if (!sqlType && (c.dialect == Dialect::Teradata || c.dialect == Dialect::QuestDb) &&
            e.binding && e.binding->scope == m.id) {
          const auto &table = m.tables.at(e.binding->table);
          if (table.definition && e.binding->column < table.definition->columns.size())
            sqlType = table.definition->columns[e.binding->column].sqlType;
        }
        if (c.dialect == Dialect::SQLServer && c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::Batch &&
            e.kind == ExprKind::Null) {
          auto type = catalogTypeFromText(Dialect::SQLServer, "int").value_or(SqlType{});
          type.nullability = Nullability::Nullable;
          sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        if (!sqlType && (c.dialect == Dialect::Trino || c.dialect == Dialect::GoogleSql ||
                         c.options.extension == SqlExtension::Redshift ||
                         c.dialect == Dialect::SparkSql || c.options.extension == SqlExtension::SapAse ||
                         c.options.extension == SqlExtension::Yellowbrick)) {
          auto type = earlyRowSourceType(m, p.expression);
          if (type.arrayDimensions || type.structured ||
              ((c.options.extension == SqlExtension::Athena || c.options.extension == SqlExtension::SapAse ||
                c.options.extension == SqlExtension::Redshift ||
                c.options.extension == SqlExtension::Yellowbrick) &&
               (type.family != TypeFamily::Unknown || !type.opaqueName.empty())))
            sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        const auto typedCategory = sqlType ? valueCategory(*sqlType) : ValueType::Unknown;
        result.columns.push_back({std::move(name),
            typedCategory == ValueType::Unknown ? e.type : typedCategory, sqlType});
      }
    }
    if (lastExcludedStar.end && result.arityKnown && result.columns.empty())
      c.report(DiagnosticCode::InvalidQueryShape, lastExcludedStar, "wildcard exclusions leave an empty projection");
    return result;
  }
  struct Lookup {
    std::vector<ColumnBinding> bindings;
    bool qualifier = false, complete = true;
  };
  Lookup lookup(const Frame &frame, const ModelExpression &e) const {
    Lookup result;
    const auto &m = *frame.query;
    const bool qualified = e.name.size() > 1;
    const std::vector<std::string> prefix(e.name.begin(), e.name.end() - 1);
    const auto sqliteName = c.dialect == Dialect::SQLite ? asciiUpper(e.name.back()) : std::string{};
    const bool rowid = sqliteName == "ROWID" || sqliteName == "_ROWID_" || sqliteName == "OID";
    if (!qualified && frame.shape) {
      result.complete = frame.shape->complete;
      for (const auto &col : frame.shape->columns) {
        if (col.bindings.empty()) continue;
        const auto &binding = col.bindings.front();
        bool matches = (m.inspection || m.vitessShow) ? asciiUpper(col.name) == asciiUpper(e.name.back())
                                                    : columnEquals(col.name, e.name.back());
        if (!matches && isDb2ForI(c.options.extension))
          for (const auto &candidate : col.bindings) {
            if (candidate.scope != m.id || candidate.table >= m.tables.size()) continue;
            const auto &table = m.tables.at(candidate.table).definition;
            if (table && candidate.column < table->columns.size()) {
              const auto &shortName = table->columns[candidate.column].db2iSystemColumn;
              if (shortName && columnEquals(shortName->name, e.name.back())) {
                matches = true;
                break;
              }
            }
          }
        if (matches) result.bindings.push_back(binding);
      }
      if (result.bindings.size() == 1 && frame.visible.size() == 1 &&
          m.tables.at(frame.visible.front()).drillFileRead)
        result.complete = true; // An inline declaration establishes this field on the only source.
      if (!rowid || !result.bindings.empty()) return result;
    }
    std::vector<ColumnBinding> hiddenRowids;
    for (auto i : frame.visible) {
      const auto &t = m.tables[i];
      if (qualified && !matchesTable(m, i, prefix, e.informixLocation.get()))
        continue;
      result.qualifier |= qualified;
      const bool inlineDrillField = qualified && bool(t.drillFileRead);
      if (!t.definition || (!t.definition->complete && !inlineDrillField)) {
        result.complete = false;
        continue;
      }
      const auto before = result.bindings.size();
      for (std::size_t j = 0; j < t.definition->columns.size(); ++j) {
        const auto &column = t.definition->columns[j];
        if (qualified && t.googleSqlUnnest &&
            (!t.googleSqlUnnest->structElement || t.googleSqlUnnest->offsetColumn == j)) continue;
        if (t.sqliteJsonWalk && column.name == "rowid") {
          if (rowid) hiddenRowids.push_back({i, j, m.id});
        } else if (declaredColumnEquals(column, e.name.back())) {
          result.bindings.push_back({i, j, m.id});
        }
      }
      if (inlineDrillField && !t.definition->complete && result.bindings.size() == before)
        result.complete = false;
      if (qualified && rowid && t.pseudo && (m.trigger || t.alias == "excluded") && result.bindings.empty())
        result.complete = false; // SQLite implicit row identity is not published by all catalogs.
    }
    if (result.bindings.empty()) result.bindings = std::move(hiddenRowids);
    return result;
  }
  void bindCouchbaseInsertSource(ModelSelect &m, const Ctes &ctes, const Frames &outer,
                                 PendingExpressions &pending) {
    const auto &input = c.model.queries.at(m.source - 1);
    ModelTable row;
    row.query = m.source;
    row.pseudo = true;
    if (!input.couchbaseProjection) {
      auto fields = output(input);
      fields.complete = fields.arityKnown = false;
      chargeColumns(fields.columns.size());
      row.definition = std::make_shared<const TableDefinition>(std::move(fields));
    }
    const Visible visible{m.tables.size()};
    m.tables.push_back(std::move(row));
    const auto shape = shapeForTables(m, visible);
    const auto &insert = *m.couchbaseInsert;
    for (const auto value : {insert.key, insert.value, insert.options})
      bind(m, value, visible, false, ctes, outer, pending, shape);
  }

  static std::string_view couchbaseSourceAlias(const ModelTable &table) {
    return table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
  }
  bool couchbaseOuterName(const Frames &outer, std::string_view name) const {
    return std::any_of(outer.rbegin(), outer.rend(), [&](const auto &frame) {
      const auto locals = couchbaseLocalNames.find(frame.query->id);
      if (locals != couchbaseLocalNames.end() && locals->second.count(name)) return true;
      return std::any_of(frame.visible.begin(), frame.visible.end(), [&](const auto index) {
        return couchbaseSourceAlias(frame.query->tables[index]) == name;
      });
    });
  }
  void bindCouchbaseUpdates(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                            const Frames &outer, PendingExpressions &pending,
                            const std::shared_ptr<const Shape> &shape) {
    const auto publish = [&](std::size_t index) {
      const auto &binding = m.couchbaseBindings[index];
      auto &locals = couchbaseLocalNames[m.id];
      const bool shadowsTarget = m.targetTable && couchbaseSourceAlias(m.tables[*m.targetTable]) == binding.name;
      if (shadowsTarget || couchbaseOuterName(outer, binding.name) || !locals.emplace(binding.name, index).second)
        c.report(DiagnosticCode::DuplicateAlias, binding.origin,
                 "Couchbase SQL++ iterator name is already in scope: " + binding.name);
    };
    const auto bindInDocument = [&](ExprId expression) {
      bind(m, expression, visible, false, ctes, outer, pending, shape);
    };
    for (const auto &term : m.couchbaseUpdates) {
      for (const auto &iterator : term.iterators) {
        bindInDocument(iterator.input);
        publish(iterator.item);
        if (iterator.position) publish(*iterator.position);
      }
      bindInDocument(term.target);
      bindInDocument(term.value);
      bindInDocument(term.when);
      if (!term.iterators.empty()) couchbaseLocalNames.erase(m.id);
    }
  }
  void bindCouchbaseDeclarations(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                                 const Frames &outer, PendingExpressions &pending,
                                 const std::shared_ptr<const Shape> &shape) {
    std::size_t next = 0;
    std::set<std::string_view> sources;
    if (!m.couchbaseBindings.empty())
      for (const auto index : visible) sources.insert(couchbaseSourceAlias(m.tables[index]));
    const auto publish = [&] {
      const auto &binding = m.couchbaseBindings[next];
      auto &locals = couchbaseLocalNames[m.id];
      if (sources.count(binding.name) || couchbaseOuterName(outer, binding.name) ||
          !locals.emplace(binding.name, next).second)
        c.report(DiagnosticCode::DuplicateAlias, binding.origin,
                 "Couchbase SQL++ variable name is already in scope: " + binding.name);
      ++next;
    };
    const auto bindValue = [&](ExprId value) {
      bind(m, value, visible, false, ctes, outer, pending, shape);
    };
    const auto is = [&](CouchbaseBindingKind kind) {
      return next < m.couchbaseBindings.size() && m.couchbaseBindings[next].kind == kind;
    };
    // Declarations become visible only after their initializer has been bound.
    // Nested queries are lowered while binding that initializer.
    while (is(CouchbaseBindingKind::Let)) {
      bindValue(m.couchbaseBindings[next].value);
      publish();
    }
    bindValue(m.where);
    for (const auto key : m.groupBy) {
      bindValue(key);
      if (is(CouchbaseBindingKind::GroupKey) && m.couchbaseBindings[next].value == key)
        publish();
    }
    if (is(CouchbaseBindingKind::GroupRows)) publish();
    while (is(CouchbaseBindingKind::Letting)) {
      bindValue(m.couchbaseBindings[next].value);
      publish();
    }
  }
  void bindCouchbaseName(ModelSelect &m, ModelExpression &e, const Visible &visible, const Frames &outer) {
    if (e.name.empty() || e.localSymbol) return;
    const auto setBinding = [&](const ModelSelect &query, std::size_t index, std::size_t firstField) {
      e.couchbaseName = CouchbaseNameBinding{index, firstField, query.id, CouchbaseNameBinding::Kind::Document};
      const auto &table = query.tables[index];
      if (e.kind == ExprKind::Star || !table.definition || e.name.size() > firstField + 1) return;
      const bool readsValue = firstField == e.name.size() && table.couchbaseSource &&
                               table.couchbaseSource->kind != CouchbaseSourceKind::Keyspace;
      if (!readsValue && firstField == e.name.size()) return;
      const auto &field = readsValue ? table.alias : e.name[firstField];
      const auto &columns = table.definition->columns;
      const auto column = std::find_if(columns.begin(), columns.end(),
                                      [&](const auto &item) { return item.name == field; });
      if (column != columns.end()) {
        e.binding = ColumnBinding{index, static_cast<std::size_t>(column - columns.begin()), query.id};
        e.type = column->type;
      }
    };
    const auto findName = [&](const ModelSelect &query, const Visible &inputs) {
      if (const auto locals = couchbaseLocalNames.find(query.id); locals != couchbaseLocalNames.end()) {
        if (const auto name = locals->second.find(e.name.front()); name != locals->second.end()) {
          e.couchbaseName = CouchbaseNameBinding{name->second, 1, query.id, CouchbaseNameBinding::Kind::Variable};
          return true;
        }
      }
      for (const auto index : inputs) {
        if (couchbaseSourceAlias(query.tables[index]) == e.name.front()) {
          setBinding(query, index, 1);
          return true;
        }
      }
      return false;
    };
    if (findName(m, visible)) return;
    for (auto it = outer.rbegin(); it != outer.rend(); ++it)
      if (findName(*it->query, it->visible)) return;
    // With one document source, an unqualified path belongs to that document,
    // even when sampled metadata has never contained the field.
    if (visible.size() == 1) {
      setBinding(m, visible.front(), 0);
      return;
    }
    if (visible.empty()) {
      for (auto it = outer.rbegin(); it != outer.rend(); ++it) {
        if (it->visible.empty()) continue;
        if (it->visible.size() == 1) {
          setBinding(*it->query, it->visible.front(), 0);
          return;
        }
        break;
      }
    }
    c.report(DiagnosticCode::AmbiguousColumn, e.origin,
             "Couchbase SQL++ field requires an unambiguous document source: " + e.name.front());
  }

  void bindRedshiftSuperAttributes(ModelExpression &expression, std::size_t receiverParts) {
    expression.redshiftSuperColumnParts = static_cast<std::uint8_t>(receiverParts);
    if (!expression.redshiftSourcePath) return;
    for (auto i = receiverParts; i < expression.name.size(); ++i)
      if (!expression.nameQuoted[i]) expression.name[i] = expression.redshiftSourcePath->at(i);
  }

  bool bindRedshiftSuperPath(const Frame &frame, ModelExpression &expression) {
    ModelExpression receiver;
    // Redshift relations can be qualified through database, schema and table.
    // Only that prefix and the receiving column participate in catalog lookup.
    const auto count = std::min<std::size_t>(4, expression.name.size() - 1);
    receiver.name.assign(expression.name.begin(), expression.name.begin() + count);
    for (; !receiver.name.empty(); receiver.name.pop_back()) {
      const auto candidate = lookup(frame, receiver);
      if (!candidate.complete) return true;
      if (candidate.bindings.empty()) {
        if (candidate.qualifier) return false;
        continue;
      }
      if (candidate.bindings.size() != 1) {
        c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                 "ambiguous Redshift SUPER path receiver: " + receiver.name.back());
        return true;
      }
      const auto binding = candidate.bindings.front();
      const auto &column = frame.query->tables[binding.table].definition->columns[binding.column];
      const auto &type = column.sqlType;
      const bool unknown = type ? type->family == TypeFamily::Unknown && type->opaqueName.empty()
                                : column.type == ValueType::Unknown;
      if ((!type || type->flavor != "redshift-super") && !unknown) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Redshift path navigation requires a SUPER column");
        return true;
      }
      expression.binding = binding;
      bindRedshiftSuperAttributes(expression, receiver.name.size());
      return true;
    }
    return false;
  }

  bool bindTrinoRowPath(const Frame &frame, ModelExpression &expression) {
    ModelExpression receiver;
    const auto count = std::min<std::size_t>(4, expression.name.size() - 1);
    receiver.name.assign(expression.name.begin(), expression.name.begin() + count);
    for (; !receiver.name.empty(); receiver.name.pop_back()) {
      checkStop(c);
      const auto candidate = lookup(frame, receiver);
      if (!candidate.complete) return true;
      if (candidate.bindings.empty()) continue;
      if (candidate.bindings.size() != 1) {
        const auto &ranges = *expression.trinoNameRanges;
        c.report(DiagnosticCode::AmbiguousColumn, {ranges.front().begin, ranges[receiver.name.size() - 1].end},
                 "ambiguous Trino row column: " + receiver.name.back());
        return true;
      }
      if (receiver.name.size() == 1 && frame.shape) {
        for (const auto &column : frame.shape->columns) {
          if (columnEquals(column.name, receiver.name.front()) && column.bindings.size() > 1) {
            expression.coalescedBindings = column.bindings;
            break;
          }
        }
      }
      if (expression.coalescedBindings.empty()) expression.binding = candidate.bindings.front();
      expression.trinoRowColumnParts = static_cast<std::uint8_t>(receiver.name.size());
      return true;
    }
    return false;
  }

  void bindName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                const Frames &outer, std::shared_ptr<const Shape> shape, bool returningColumn = false) {
    if (c.dialect == Dialect::CouchbaseSql) {
      bindCouchbaseName(m, e, visible, outer);
      return;
    }
    if (mySqlTransitionRow(m.context, e)) return;
    if (c.options.extension == SqlExtension::IvorySql && m.context.ivorySqlMode == IvorySqlMode::Oracle &&
        e.kind == ExprKind::Name && e.name.size() == 1 &&
        (e.nameQuoted.empty() || !e.nameQuoted.front()) &&
        (e.name.front() == "sysdate" || e.name.front() == "systimestamp")) {
      static const auto date = [] {
        SqlType type;
        type.family = TypeFamily::Date;
        return std::make_shared<const SqlType>(std::move(type));
      }();
      static const auto timestamp = [] {
        SqlType type;
        type.family = TypeFamily::Timestamp;
        type.timeZone = TimeZoneKind::With;
        return std::make_shared<const SqlType>(std::move(type));
      }();
      e.routineType = e.name.front() == "sysdate" ? date : timestamp;
      e.kind = ExprKind::Call;
      e.routineKind = RoutineKind::Scalar;
      e.routineResolved = true;
      e.routineVolatility = FunctionVolatility::Stable;
      return;
    }
    if (c.dialect == Dialect::IoTDbTree) {
      // IoTDB aligns device paths independently; incomplete schema or an
      // absent measurement produces no matches, rather than an unknown-column error.
      if (e.kind != ExprKind::Name || e.name.size() != 1 || visible.size() != 1) return;
      const auto index = visible.front();
      const auto &table = m.tables[index];
      if (!table.definition) return;
      const auto &columns = table.definition->columns;
      for (std::size_t i = 0; i < columns.size(); ++i) {
        checkStop(c);
        if (columns[i].name != e.name.front()) continue;
        e.binding = ColumnBinding{index, i, m.id};
        e.type = columns[i].type;
        return;
      }
      return;
    }
    if (e.value=="MYSQL_ROUTINE_INTEGER") {
      // stable_integer's ident denotes a stored-program local, even when a
      // query column has the same spelling. It is not a general column expr.
      if (!e.localSymbol)
        c.report(DiagnosticCode::UnknownColumn,e.origin,
                 "this MySQL window argument requires a declared routine integer variable");
      return;
    }
    // A colon explicitly selects a Firebird record variable. An unadorned
    // qualifier can instead refer to a SQL table or RETURNING row version.
    const bool firebirdImplicitRecord = m.context.firebirdPsql && e.localRecordMember &&
        m.context.environment == SemanticEnvironment::Sql && e.kind == ExprKind::Name;
    const auto iterand = e.oracleIteratorSymbol;
    if (e.duckDbLambdaSymbol || e.name.empty() ||
        (iterand && outer.empty() && m.context.localPolicy == LocalNamePolicy::PreferLocals) ||
        (e.localSymbol && !firebirdImplicitRecord &&
        m.context.localPolicy == LocalNamePolicy::PreferLocals))
      return;
    auto local = e.localSymbol;
    const auto bindSequence = [&] {
      if (c.dialect != Dialect::Oracle || c.options.extension != SqlExtension::None ||
          e.kind != ExprKind::Name || local || iterand || e.localRecord || e.name.size() < 2 || e.name.size() > 3 ||
          !isOracleSequenceMember(e.name.back())) return false;
      if (returningColumn) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "Oracle RETURNING row versions cannot qualify a sequence");
        return true;
      }
      e.kind = ExprKind::OracleSequenceValue;
      e.value = std::move(e.name.back());
      e.name.pop_back();
      if (!e.nameQuoted.empty()) e.nameQuoted.pop_back();
      e.type = ValueType::Decimal;
      return true;
    };
    Frames frames = outer;
    frames.push_back({&m, visible, shape});
    const bool qualified = e.name.size() > 1, star = e.kind == ExprKind::Star;
    const auto versionColumn = c.dialect == Dialect::Oracle && !star
        ? oracleVersionColumnType(e.name.back()) : std::optional<SqlType>{};
    const bool returningRowid = returningColumn && e.name.back() == "ROWID";
    const std::vector<std::string> prefix = (versionColumn || returningRowid) && qualified
        ? std::vector<std::string>(e.name.begin(), e.name.end() - 1) : std::vector<std::string>{};
    for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
      if (c.dialect == Dialect::GoogleSql && e.name.size() <= 2) {
        const auto source = std::find_if(it->visible.begin(), it->visible.end(), [&](const auto index) {
          const auto &table = it->query->tables[index];
          const bool valueTable = table.googleSqlUnnest ||
              (table.query && c.model.queries.at(table.query - 1).googleSqlValueTable);
          const auto &alias = it->query->scope.tables[index].name;
          return valueTable && !alias.empty() && relationEquals(alias, e.name.front());
        });
        if (source != it->visible.end()) {
          const auto &table = it->query->tables[*source];
          if (!qualified && !star) {
            e.rowBinding = RowBinding{*source, it->query->id};
            return;
          }
          if (qualified && table.definition && table.definition->complete) {
            bool scalar = false;
            if (table.googleSqlUnnest) scalar = !table.googleSqlUnnest->structElement;
            else {
              const auto type = googleSqlEarlyValueType(c.model.queries.at(table.query - 1));
              scalar = !type.structured || type.arrayDimensions;
            }
            if (scalar) {
              c.report(DiagnosticCode::InvalidQueryShape, e.origin, "a scalar GoogleSQL value table has no fields");
              return;
            }
          }
        }
      }
      auto found = lookup(*it, e);
      if (c.dialect == Dialect::Trino && !star && qualified && found.complete && found.bindings.empty() &&
          e.trinoNameRanges && bindTrinoRowPath(*it, e)) return;
      if (c.options.extension == SqlExtension::Redshift && !local && !star && qualified && found.bindings.empty()) {
        if (found.qualifier) {
          const auto source = std::find_if(it->visible.begin(), it->visible.end(), [&](auto index) {
            const auto &table = it->query->tables.at(index);
            return table.redshiftSuperSource && table.redshiftSuperSource->syntax.kind != RedshiftSuperSourceKind::Unnest &&
                relationEquals(table.alias, e.name.front());
          });
          if (source != it->visible.end()) {
            e.binding = ColumnBinding{*source, 0, it->query->id};
            bindRedshiftSuperAttributes(e, 1);
            return;
          }
        }
        if ((!found.qualifier || e.name.size() > 2) && bindRedshiftSuperPath(*it, e)) return;
      }
      if (qualified && !found.qualifier)
        continue;
      if (returningRowid && found.bindings.empty()) {
        std::size_t sources = 0;
        for (const auto i : it->visible) {
          const auto &table = it->query->tables[i];
          if (!table.query && !table.pseudo && !table.name.empty() &&
              (!qualified || matchesTable(*it->query, i, prefix))) ++sources;
        }
        if (sources == 1) {
          e.value = "ORACLE_RETURNING_ROWID";
          return;
        }
        if (sources > 1) {
          c.report(DiagnosticCode::AmbiguousColumn, e.origin, "ROWID in RETURNING names more than one relation");
          return;
        }
      }
      if (firebirdImplicitRecord && found.qualifier) {
        local = e.localSymbol = 0;
        e.localRecordMember = false;
        e.localRecordMembers = 0;
        e.localRecord.reset();
        e.type = ValueType::Unknown;
      }
      const auto bindRow = [&] {
        const bool triggerRow = it->query->trigger && it->query->trigger->postgres;
        const bool wholeRow = !star && !qualified &&
            hasFeatureGrammar(activeProfile(), SqlFeature::PostgresCompositeFields);
        if (!it->query->postgresReturning && !it->query->firebirdReturning && !triggerRow && !wholeRow) return false;
        for (const auto index : it->visible) {
          const auto &table = it->query->tables.at(index);
          const auto alias = table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
          if ((table.rowVersion || (triggerRow && table.pseudo) || (wholeRow && !table.pseudo)) &&
              !alias.empty() && relationEquals(alias, e.name.front())) {
            e.rowBinding = RowBinding{index, it->query->id};
            return true;
          }
        }
        return false;
      };
      if (star) {
        if (e.localRecordMember && m.context.localPolicy == LocalNamePolicy::ErrorOnConflict)
          c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                   "procedural record conflicts with relation: " + e.name.front());
        else if (e.name.size() == 2) bindRow();
        return;
      }
      if (versionColumn && found.bindings.empty() && !local) {
        for (const auto tableIndex : it->visible) {
          const auto &table = it->query->tables.at(tableIndex);
          if (!table.oracleFlashback || !table.oracleFlashback->versions ||
              (qualified && !matchesTable(*it->query, tableIndex, prefix))) continue;
          e.oracleVersionColumn = true;
          e.type = valueCategory(*versionColumn);
          return;
        }
      }
      if (!found.complete) {
        if (local) {
          // An Oracle cursor formal keeps its source name when regenerated.
          // Leave its unqualified SQL reference unresolved until metadata
          // determines whether a column shadows it.
          const auto exact = [&](const auto &candidate) {
            return candidate.symbol == local &&
                   (c.dialect == Dialect::SqlAnywhere ||
                    (candidate.name == e.name && candidate.preserveUnresolvedSpelling));
          };
          if (std::any_of(m.context.localSymbols().begin(), m.context.localSymbols().end(), exact)) {
            e.localSymbol = 0;
            e.type = ValueType::Unknown;
          } else {
            c.report(DiagnosticCode::UnsupportedSyntax, e.origin,
                     "cannot resolve column/local-variable precedence without "
                     "complete table metadata");
          }
        }
        return; // Unresolved local tables may shadow outer columns.
      }
      if (local && !found.bindings.empty()) {
        if (m.context.localPolicy == LocalNamePolicy::ErrorOnConflict) {
          c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                   "procedural variable conflicts with column: " +
                       e.name.back());
          return;
        }
        e.localSymbol = 0;
        e.localRecordMember = false;
        e.localRecordMembers = 0;
        e.localRecord.reset();
      }
      if (found.bindings.size() > 1) {
        c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                 "ambiguous column: " + e.name.back());
        return;
      }
      if (found.bindings.size() == 1) {
        e.oracleIteratorSymbol = 0;
        e.oracleCollectionValue.reset();
        if (!qualified && it->shape)
          for (const auto &col : it->shape->columns)
            if (columnEquals(col.name, e.name.back()) &&
                col.bindings.size() > 1) {
              e.coalescedBindings = col.bindings;
              e.type = col.type;
              return;
            }
        e.binding = found.bindings[0];
        e.type = it->query->tables[e.binding->table]
                     .definition->columns[e.binding->column]
                     .type;
        return;
      }
      if (qualified) {
        if (local || iterand)
          return;
        if (bindSequence()) return;
        c.report(DiagnosticCode::UnknownColumn, e.origin,
                 "column not found in the nearest matching table scope");
        return;
      }
      if (e.name.size() == 1 && bindRow()) return;
    }
    if (local || iterand)
      return;
    if (bindSequence()) return;
    if (e.localRecord && e.localRecord->complete) {
      c.report(DiagnosticCode::UnknownColumn, e.origin,
               "field not found in procedural record: " + e.name.back());
      return;
    }
    c.report(DiagnosticCode::UnknownColumn, e.origin,
             qualified ? "unknown or out-of-scope table qualifier"
                       : "column not found: " + e.name.back());
  }
  std::vector<std::string_view> namedActuals(const ModelSelect &query,
                                             const std::vector<ExprId> &arguments) const {
    if (c.dialect != Dialect::PostgreSQL && c.dialect != Dialect::Oracle && !query.sqlServerExecute) return {};
    std::vector<std::string_view> names;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
      const auto &actual = query.expressions.at(arguments[i]);
      if (actual.kind != ExprKind::NamedArgument) continue;
      if (names.empty()) names.resize(arguments.size());
      names[i] = actual.name.front();
    }
    return names;
  }
  bool namedActualsMatch(const RoutineDefinition &routine,
                         const std::vector<std::string_view> &named) const {
    if (named.empty() || !routine.parameters) return true;
    const auto &formals = *routine.parameters;
    std::vector<bool> assigned(formals.size());
    for (std::size_t i = 0; i < named.size(); ++i) {
      std::size_t position = i;
      if (!named[i].empty()) {
        const auto parameter = std::find_if(formals.begin(), formals.end(), [&](const auto &formal) {
          return formal.name == named[i] || (c.options.extension == SqlExtension::DuckDb &&
                 asciiUpper(formal.name) == asciiUpper(named[i])) || (c.dialect == Dialect::SQLServer && catalog &&
                                             catalog->columnNameEquals(formal.name, named[i]));
        });
        if (parameter == formals.end() || (parameter->variadic && c.dialect == Dialect::PostgreSQL))
          return false;
        position = std::size_t(parameter - formals.begin());
      }
      if (position >= formals.size()) {
        if (routine.variadic && named[i].empty()) continue;
        return false;
      }
      if (assigned[position]) return false;
      assigned[position] = true;
    }
    for (std::size_t i = 0; i < formals.size(); ++i)
      if (!assigned[i] && formals[i].defaultKnown && !formals[i].hasDefault && !formals[i].variadic)
        return false;
    return true;
  }
  void bindOracleRecordConstructor(ModelSelect &query, ModelExpression &call, const RoutineDefinition &routine) {
    if (!c.options.oracleAtLeast(18)) {
      c.report(DiagnosticCode::UnsupportedVersion, call.origin, "record qualified expressions require Oracle 18 or later");
      return;
    }
    call.oracleRecordConstructor = routine.oracleRecordType;
    const auto &fields = *routine.parameters;
    std::vector<bool> initialized(fields.size());
    std::unordered_map<std::string_view, std::size_t> offsets;
    if (std::any_of(call.operands.begin(), call.operands.end(), [&](auto id) {
          return query.expressions.at(id).kind == ExprKind::NamedArgument;
        })) {
      offsets.reserve(fields.size());
      for (std::size_t i = 0; i < fields.size(); ++i) offsets.emplace(fields[i].name, i);
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < call.operands.size(); ++i) {
      checkStop(c);
      auto &argument = query.expressions.at(call.operands[i]);
      const bool named = argument.kind == ExprKind::NamedArgument;
      if (named && argument.name.front() == "OTHERS" && (argument.nameQuoted.empty() || !argument.nameQuoted.front())) {
        if (!c.options.oracleAtLeast(21))
          c.report(DiagnosticCode::UnsupportedVersion, argument.origin, "record OTHERS requires Oracle 21 or later");
        else if (i + 1 != call.operands.size())
          c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "OTHERS must follow all explicit record fields");
        else if (std::find(initialized.begin(), initialized.end(), false) == initialized.end())
          c.report(DiagnosticCode::RoutineArgumentCount, argument.origin, "OTHERS has no remaining record fields");
        else {
          argument.oracleRecordOthers = true;
          const auto &value = query.expressions.at(argument.operands.front());
          if (value.kind == ExprKind::Null)
            for (std::size_t field = 0; field < fields.size(); ++field)
              if (!initialized[field] && fields[field].notNull) {
                c.report(DiagnosticCode::InvalidQueryShape, value.origin, "record OTHERS cannot initialize a NOT NULL field with NULL");
                break;
              }
        }
        continue;
      }
      std::size_t index = next;
      if (named) {
        const auto field = offsets.find(argument.name.front());
        if (field == offsets.end()) {
          c.report(DiagnosticCode::RoutineArgumentName, argument.origin,
                   "unknown record constructor field: " + argument.name.front());
          continue;
        }
        index = field->second;
      } else {
        ++next;
      }
      if (index >= fields.size())
        c.report(DiagnosticCode::RoutineArgumentCount, argument.origin, "too many record constructor arguments");
      else if (initialized[index])
        c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "record constructor field initialized more than once");
      else {
        initialized[index] = true;
        const auto &value = named ? query.expressions.at(argument.operands.front()) : argument;
        if (fields[index].notNull && value.kind == ExprKind::Null)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "cannot initialize a NOT NULL record field with NULL");
      }
    }
  }
  void validateSqlServerTableArguments(const ModelStatement &query, const std::vector<ExprId> &arguments,
                                       std::size_t count, const RoutineDefinition &routine) {
    if (!routine.parameters) return;
    const auto &formals = *routine.parameters;
    for (std::size_t index = 0; index < count; ++index) {
      checkStop(c);
      const auto *value = &query.expressions.at(arguments.at(index));
      std::size_t position = index;
      if (value->kind == ExprKind::NamedArgument) {
        const auto formal = std::find_if(formals.begin(), formals.end(), [&](const auto &parameter) {
          return columnEquals(parameter.name, value->name.front());
        });
        if (formal == formals.end()) continue;
        position = std::size_t(formal - formals.begin());
        value = &query.expressions.at(value->operands.front());
      }
      if (position >= formals.size()) continue;
      const auto &formal = formals[position];
      const bool output = value->kind == ExprKind::OutputArgument;
      if (output) value = &query.expressions.at(value->operands.front());
      const auto *table = value->kind == ExprKind::Parameter
          ? sqlServerLocalTableBinding(query.context, value->value) : nullptr;
      if (!formal.sqlServerReadOnly) {
        if (table)
          c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                   "a scalar parameter cannot receive a table variable: @" + formal.name);
        continue;
      }
      if (value->kind == ExprKind::Default) continue;
      if (output || value->kind != ExprKind::Parameter || value->sqlServerScalar || value->localSymbol) {
        c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                 "parameter @" + formal.name + " requires a read-only table input");
      } else if (table && ((!table->declaredType && !table->readOnly) ||
                 (table->declaredType && formal.sqlServerTableType &&
                  !sqlServerSameTableType(catalog, *table->declaredType, *formal.sqlServerTableType)))) {
        c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                 "parameter @" + formal.name + " requires table type " + formal.typeName);
      }
    }
  }
  ValueType validateRoutine(const std::vector<std::string> &name,
                            std::size_t arguments, bool procedure,
                            SourceRange origin, ModelExpression *call = nullptr,
                            const std::vector<std::string_view> &named = {},
                            bool executedModule = false, ModelSelect *owner = nullptr,
                            bool rowSource = false,
                            std::shared_ptr<const std::vector<RoutineFormalParameter>> *macroFormals = nullptr) {
    const auto scalarModule = [&](const RoutineDefinition &routine) {
      return executedModule && !routine.procedure &&
          (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown);
    };
    bool localName = false, matched = false, matchingArity = false;
    const auto accepts = [&](const RoutineDefinition &routine) {
      if (arguments < routine.minArguments || (!routine.variadic && arguments > routine.maxArguments))
        return false;
      matchingArity = true;
      return namedActualsMatch(routine, named);
    };
    ValueType result = ValueType::Unknown;
    const RoutineDefinition *sqlServerSignature = nullptr;
    bool matchedMultiple = false;
    const auto validateTableArguments = [&] {
      if (sqlServerSignature && !matchedMultiple)
        validateSqlServerTableArguments(*owner, call ? call->operands : owner->arguments, arguments,
                                        *sqlServerSignature);
    };
    auto merge = [&](const RoutineDefinition &routine) {
      if (c.dialect == Dialect::SQLServer && owner) {
        matchedMultiple |= bool(sqlServerSignature);
        sqlServerSignature = &routine;
      }
      const auto macro = names.environment == SemanticEnvironment::Sql ? routine.oracleSqlMacro : std::nullopt;
      const auto type = macro ? ValueType::Unknown : routine.resultType;
      const auto sqlType = macro ? nullptr : routine.sqlType;
      if (macro) {
        const auto status = featureStatus(c.dialect, c.options, oracleMacroFeature(*macro));
        if (status != FeatureStatus::Available)
          c.report(status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                                                                   DiagnosticCode::UnsupportedSyntax,
                   origin, "this SQL macro invocation requires a compatible Oracle version");
        else if ((*macro == OracleSqlMacroKind::Table) != rowSource)
          c.report(DiagnosticCode::InvalidQueryShape, origin, *macro == OracleSqlMacroKind::Table
              ? "a table SQL macro is only allowed in FROM"
              : "a scalar SQL macro cannot be used as a FROM row source");
      }
      if(call) {
        if (macro) call->oracleMacroExpansion = macro;
        if (macroFormals)
          *macroFormals = macro && !matched ? routine.parameters : nullptr;
        const auto kind = macro == OracleSqlMacroKind::Table ? RoutineKind::TableFunction :
            routine.procedure ? RoutineKind::Procedure : routine.kind;
        if(!matched) {
          call->routineKind=kind;call->routineVolatility=routine.volatility;
          call->routineSchema=routine.schema;call->routineType=sqlType;
          call->oracleCollectionValue=routine.oracleResultCollection;
        } else {
          if(!call->routineType || !sqlType || *call->routineType!=*sqlType)call->routineType.reset();
          if(call->routineKind!=kind)call->routineKind=RoutineKind::Unknown;
          if(call->routineVolatility==FunctionVolatility::Unknown || routine.volatility==FunctionVolatility::Unknown)
            call->routineVolatility=FunctionVolatility::Unknown;
          else if(static_cast<int>(routine.volatility)>static_cast<int>(call->routineVolatility))call->routineVolatility=routine.volatility;
          if(call->routineSchema!=routine.schema)call->routineSchema.clear();
          if(call->oracleCollectionValue!=routine.oracleResultCollection)call->oracleCollectionValue.reset();
        }
        call->routineResolved=true;
      }
      if (!matched) {
        matched = true;
        result = type;
      } else if (result != type)
        result = ValueType::Unknown;
    };
    if (!procedure && c.options.extension == SqlExtension::DuckDb)
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
        if (const auto macro = script->duckDbMacro(names, name, rowSource)) {
          if (accepts(*macro)) merge(*macro);
          else c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
                        origin, matchingArity ? "named arguments do not match the DuckDB macro signature"
                                              : "argument count does not match the DuckDB macro signature");
          return result;
        }
    if (c.dialect == Dialect::Oracle) {
      for (const auto &routine : names.routines) {
        if (!oracleLocalRoutineMatches(routine, name)) continue;
        localName = true;
        if (names.environment == SemanticEnvironment::Sql) {
          c.report(DiagnosticCode::InvalidQueryShape, origin, "PL/SQL local subprogram cannot be invoked from SQL");
          return ValueType::Unknown;
        }
        if (routine.oracleRecordType && call && owner) {
          bindOracleRecordConstructor(*owner, *call, routine);
          merge(routine);
          return result;
        }
        if (routine.oracleAssociativeType && call) {
          call->oracleAssociativeConstructor = routine.oracleAssociativeType;
          call->oracleAssociativeIndex = routine.oracleAssociativeIndex;
          merge(routine);
          return result;
        }
        if (routine.procedure == procedure && accepts(routine)) merge(routine);
      }
      if (matched) return result;
      if (localName) {
        c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
            origin, matchingArity ? "named arguments do not match the local subprogram signature"
                                  : "no local subprogram overload accepts this invocation");
        return ValueType::Unknown;
      }
      if (call && !procedure && names.environment != SemanticEnvironment::Sql && c.options.extension == SqlExtension::None)
        if (auto systemCollection = oracleSystemCollection(name)) {
          call->oracleCollectionValue = std::move(systemCollection);
          call->routineKind = RoutineKind::Scalar;
          call->routineResolved = true;
          SqlType type;
          type.opaqueName = name;
          call->routineType = std::make_shared<const SqlType>(std::move(type));
          return ValueType::Unknown;
        }
    }
    for (const auto &routine : names.routines) {
      if (routine.proceduralScope || name.empty() || name.size() > 3 ||
          (c.dialect == Dialect::Db2 && name.size() == 1) ||
          (routine.procedure != procedure && !scalarModule(routine)))
        continue;
      const auto database = name.size() == 3 ? name[0] : names.database;
      const auto schema =
          name.size() > 1 ? name[name.size() - 2] : names.schema;
      const bool matches = routine.packageName.empty()
          ? routine.database == database && routine.schema == schema &&
                 relationEquals(routine.name, name.back())
          : oraclePackagedRoutineMatches(names, routine, name);
      if (!matches) continue;
      localName = true;
      if (accepts(routine)) merge(routine);
    }
    if (matched) {
      validateTableArguments();
      return result;
    }
    if (localName) {
      c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount, origin,
               matchingArity ? "named arguments do not match the declared routine signature"
                             : "no declared routine overload accepts this argument count");
      return ValueType::Unknown;
    }
    const auto nativeFallback = [&]() -> std::optional<ValueType> {
      if (procedure || !call || c.options.extension == SqlExtension::None) return {};
      const auto builtin = builtinOperator(activeProfile(), name, call->nameQuoted, arguments);
      if (!builtin || builtin->nativeProfile == SqlExtension::None) return {};
      if (c.dialect != Dialect::PostgreSQL || !builtin->nativeResult) return builtin->fixedResult;
      const bool catalogFirst = name.size() == 2 || postgresCatalogOperatorsFirst(names);
      if (catalogFirst &&
          arguments >= builtin->minArguments && arguments <= builtin->maxArguments) {
        if (builtin->nativeFormals && !named.empty()) {
          RoutineDefinition signature;
          signature.parameters = builtin->nativeFormals;
          if (!namedActualsMatch(signature, named)) {
            c.report(DiagnosticCode::RoutineArgumentName, origin,
                     "named arguments do not match the native " + builtin->name + " signature");
            return ValueType::Unknown;
          }
        }
        if (named.empty() || builtin->nativeFormals) {
          call->routineSchema = "pg_catalog";
          call->routineType = builtin->nativeResult;
          call->routineKind = builtin->kind;
          call->routineVolatility = builtin->volatility;
          call->routineResolved = true;
        }
      }
      return builtin->fixedResult;
    };
    if (!catalog || names.cockroachHistoricalRead)
      return nativeFallback().value_or(ValueType::Unknown);
    auto candidates = catalog->findRoutines(names, name, procedure);
    if (executedModule) {
      for (auto &routine : catalog->findRoutines(names, name, false))
        if (scalarModule(routine)) candidates.push_back(std::move(routine));
    }
    if (candidates.empty()) {
      if (const auto builtin = nativeFallback()) return *builtin;
      // Synonyms, system modules and remote targets may be absent from the local SQL Server catalog.
      if (!executedModule && catalog->routineLookupComplete(names, name, procedure))
        c.report(DiagnosticCode::UnknownRoutine, origin,
                 "routine not found in current metadata snapshot");
      return ValueType::Unknown;
    }
    // SQLite resolves a matching fixed-arity overload before a variadic one
    // (e.g. one-argument aggregate max versus multi-argument scalar max).
    // Other dialects also need argument type resolution; do not guess from
    // counts alone there and hide an ambiguous aggregate/scalar category.
    const bool fixedSqlite=names.dialect==Dialect::SQLite &&
      std::any_of(candidates.begin(),candidates.end(),[&](const auto &candidate){
        return !candidate.variadic && arguments>=candidate.minArguments && arguments<=candidate.maxArguments;
      });
    // A fixed zero-argument pg_catalog window function wins over a
    // variadic signature from that same schema (e.g. RANK's hypothetical
    // aggregate overload). There are no argument types to disambiguate.
    const bool pgFixedWindow=names.dialect==Dialect::PostgreSQL && !arguments &&
      std::any_of(candidates.begin(),candidates.end(),[](const auto &candidate) {
        return candidate.schema=="pg_catalog" && !candidate.variadic &&
               !candidate.maxArguments && candidate.kind==RoutineKind::Window;
      });
    for (const auto &candidate : candidates)
      if ((!fixedSqlite || !candidate.variadic) &&
          !(pgFixedWindow && candidate.schema=="pg_catalog" && candidate.variadic) && accepts(candidate))
        merge(candidate);
    if (matched) {
      validateTableArguments();
      return result;
    }
    c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount, origin,
             matchingArity ? "named arguments do not match a visible routine signature"
                           : "no cached routine overload accepts this argument count");
    return ValueType::Unknown;
  }
  bool bindAlias(ModelSelect &m, ModelExpression &expression,
                 const Visible &visible, std::shared_ptr<const Shape> shape,
                 bool inputFirst, bool groupInputOnly = false) {
    if (expression.kind != ExprKind::Name || expression.name.size() != 1 || expression.exasolLocalAlias ||
        (expression.localSymbol &&
         m.context.localPolicy == LocalNamePolicy::PreferLocals))
      return false;
    if (inputFirst) {
      const auto input = lookup(Frame{&m, visible, shape}, expression);
      if (!input.complete)
        return false;
      if (!input.bindings.empty()) {
        if (!groupInputOnly)
          return false;
        for (auto id : m.groupBy) {
          const auto &group = m.expressions.at(id);
          if (group.binding &&
              std::any_of(input.bindings.begin(), input.bindings.end(),
                          [&](const auto &candidate) {
                            return candidate.table == group.binding->table &&
                                   candidate.column == group.binding->column;
                          }))
            return false;
        }
      }
    }
    std::size_t matches = 0;
    for (std::size_t index = 0; index < m.projections.size(); ++index) {
      const auto &p = m.projections[index];
      if (p.compositeFields) {
        const auto &fields = p.compositeFields->columns;
        for (std::size_t field = 0; field < fields.size(); ++field)
          if (columnEquals(fields[field].name, expression.name.front())) {
            ++matches;
            expression.outputColumn = index;
            expression.expandedOutputField = std::uint32_t(field + 1);
            expression.type = fields[field].type;
          }
      } else if (!p.alias.empty() && columnEquals(p.alias, expression.name[0])) {
        ++matches;
        expression.outputColumn = index;
        expression.expandedOutputField = 0;
        expression.type = m.expressions[p.expression].type;
      }
    }
    if (matches > 1)
      c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
               "ambiguous output alias");
    return matches > 0;
  }
  std::shared_ptr<const TableDefinition> bindOracleMacroRelation(const ModelExpression &operand, const Ctes &ctes) {
    if (operand.name.size() == 1) {
      if (const auto *cte = ctes.find(cteKey(operand.name.front()))) {
        if (cte->query && cte->hasRows) return cte->table;
        c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                 "SQL macro table descriptor requires a visible CTE that returns rows");
        return {};
      }
    }
    if (!catalog) return {};
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
      auto resolved = script->resolveOracleRelation(names, operand.name);
      if (resolved.table) {
        chargeColumns(resolved.table->columns.size());
        return std::make_shared<const TableDefinition>(std::move(*resolved.table));
      }
      using Resolution = OracleSynonymResolution;
      if (resolved.synonym == Resolution::Resolved || resolved.synonym == Resolution::Provisional ||
          resolved.synonym == Resolution::Unresolved || resolved.synonym == Resolution::Remote) return {};
      if (resolved.synonym == Resolution::Broken || resolved.synonym == Resolution::Cycle ||
          resolved.synonym == Resolution::DepthLimit) {
        c.report(DiagnosticCode::UnknownTable, operand.origin, "cannot resolve synonym used as a SQL macro table descriptor");
        return {};
      }
    } else if (auto definition = catalog->findTable(names, operand.name)) {
      chargeColumns(definition->columns.size());
      return std::make_shared<const TableDefinition>(std::move(*definition));
    }
    if (catalog->tableLookupComplete(names, operand.name))
      c.report(DiagnosticCode::UnknownTable, operand.origin, "table not found for SQL macro table descriptor");
    return {};
  }
  void bindOracleMacroOperands(ModelSelect &query, const ModelExpression &call,
                               const std::vector<RoutineFormalParameter> &formals, const Ctes &ctes) {
    using Kind = OracleMacroOperandKind;
    if (std::none_of(formals.begin(), formals.end(), [](const auto &formal) {
          return formal.oracleMacroOperand != Kind::Scalar;
        })) return;
    std::unordered_map<std::string_view, std::size_t> byName;
    for (std::size_t i = 0; i < call.operands.size(); ++i) {
      checkStop(c);
      const auto &argument = query.expressions.at(call.operands[i]);
      const bool named = argument.kind == ExprKind::NamedArgument;
      auto position = i;
      if (named) {
        if (byName.empty())
          for (std::size_t index = 0; index < formals.size(); ++index)
            byName.emplace(formals[index].name, index);
        const auto found = byName.find(argument.name.front());
        if (found == byName.end()) continue;
        position = found->second;
      }
      if (position >= formals.size()) continue;
      auto &operand = named ? query.expressions.at(argument.operands.front()) : query.expressions.at(call.operands[i]);
      const auto kind = formals[position].oracleMacroOperand;
      if (kind == Kind::Relation) {
        if (operand.kind != ExprKind::Name || operand.name.empty() || operand.name.size() > 2) {
          c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                   "DBMS_TF.TABLE_T requires a table, view, synonym or CTE name");
          continue;
        }
        operand.oracleMacroOperand = std::make_shared<const OracleMacroOperand>(
            OracleMacroOperand{kind, bindOracleMacroRelation(operand, ctes)});
      } else if (kind == Kind::ColumnNames) {
        // The macro decides how to use these names. The native database allows
        // descriptors to contain names absent from a particular input table.
        operand.oracleMacroOperand = std::make_shared<const OracleMacroOperand>(OracleMacroOperand{kind, {}});
        const bool valid = operand.kind == ExprKind::Call && operand.name.size() == 1 &&
            operand.name.front() == "COLUMNS" && (operand.nameQuoted.empty() || !operand.nameQuoted.front()) &&
            !operand.operands.empty() && !operand.distinct && !operand.withinGroup &&
            std::all_of(operand.operands.begin(), operand.operands.end(), [&](auto id) {
              const auto &name = query.expressions.at(id);
              return name.kind == ExprKind::Name && name.name.size() == 1;
            });
        if (!valid)
          c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                   "DBMS_TF.COLUMNS_T requires COLUMNS with one or more unqualified identifiers");
      }
    }
  }
  bool bindSqliteBooleanName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                             const Frames &outer, const std::shared_ptr<const Shape> &shape) {
    if (c.dialect != Dialect::SQLite || e.kind != ExprKind::Boolean)
      return false;
    e.unresolvedBooleanName = false;
    e.type = ValueType::Boolean;
    auto candidate = e;
    candidate.kind = ExprKind::Name;
    candidate.name = {e.value};
    candidate.value.clear();
    candidate.type = ValueType::Unknown;
    const auto inspect = [&](const Frame &frame) {
      const auto found = lookup(frame, candidate);
      if (!found.complete) {
        e.unresolvedBooleanName = true;
        e.type = ValueType::Unknown;
        return true;
      }
      if (found.bindings.empty()) return false;
      e = std::move(candidate);
      bindName(m, e, visible, outer, shape);
      return true;
    };
    if (inspect(Frame{&m, visible, shape})) return true;
    for (auto it = outer.rbegin(); it != outer.rend(); ++it)
      if (inspect(*it)) return true;
    return false;
  }
  void setPostgresComposite(ModelExpression &expression, std::shared_ptr<const TableDefinition> shape,
                            SqlType type) {
    if (!shape) return;
    type.nullability = Nullability::Unknown; // The inference pass still owns expression nullability.
    try {
      const bool array = type.arrayDimensions != 0;
      expression.sqlType = c.model.types.intern(std::move(type), c.options.limits.types);
      expression.postgresCompositeResult = std::move(shape);
      expression.postgresCompositeArray = array;
    } catch (const std::length_error &error) {
      limit(error.what());
    } catch (const std::invalid_argument &) {
      // Optional catalog facts outside the compiler's type domain stay unknown.
    }
  }

  void bindPostgresCompositeType(ModelExpression &expression, const SqlType *type,
                                 bool constructArray = false) {
    if (!type || type->opaqueName.empty()) return;
    const auto object = catalog->findPostgresType(names, type->opaqueName);
    if (!object || !object->postgresType || !object->postgresType->composite) return;
    auto bound = *type;
    if (constructArray) bound.arrayDimensions = 1; // PostgreSQL does not enforce a type's rank.
    setPostgresComposite(expression, object->postgresType->composite, std::move(bound));
  }

  void bindPostgresCompositeExpression(ModelSelect &query, ModelExpression &expression) {
    if (expression.operands.empty()) return;
    const auto &input = query.expressions.at(expression.operands.front());
    if (expression.kind == ExprKind::PostgresCompositeField) {
      if (const auto *shape = postgresCompositeDefinition(c.model, input, c.options, &query)) {
        const auto field = std::find_if(shape->columns.begin(), shape->columns.end(),
                                        [&](const auto &column) { return column.name == expression.name.front(); });
        if (field != shape->columns.end()) bindPostgresCompositeType(expression, field->sqlType.get());
      }
    } else if (expression.kind == ExprKind::Subscript) {
      if (!input.postgresCompositeArray || !input.sqlType) return;
      auto type = c.model.types.get(input.sqlType);
      if (std::all_of(expression.value.begin(), expression.value.end(),
                      [](char axis) { return axis == char(SubscriptKind::Index); }))
        type.arrayDimensions = 0;
      setPostgresComposite(expression, input.postgresCompositeResult, std::move(type));
    } else {
      const ModelExpression *element = nullptr;
      for (const auto id : expression.operands) {
        const auto &value = query.expressions.at(id);
        if (value.kind == ExprKind::Null) continue;
        if (!value.postgresCompositeResult || !value.sqlType ||
            (element && element->postgresCompositeResult != value.postgresCompositeResult)) return;
        element = &value;
      }
      if (element) {
        auto type = c.model.types.get(element->sqlType);
        type.arrayDimensions = 1;
        setPostgresComposite(expression, element->postgresCompositeResult, std::move(type));
      }
    }
  }

  void prepareSqlServerMethodType(const ModelSelect &query, ModelExpression &expression) {
    SqlType type;
    if (expression.castType && sqlServerMethodOwner(expression.castType->name)) {
      const auto declared = resolveDeclaredType(*expression.castType, activeProfile(), TypeUse::Cast);
      if (!declared.error.empty()) return;
      type = declared.type;
    } else if (expression.kind == ExprKind::SqlServerTypeMethod) {
      const bool scoped = expression.value == "::";
      const auto owner = scoped ? sqlServerMethodOwner(expression.name, true) : sqlServerMethodOwner(
          c.model.types.get(query.expressions.at(expression.operands.front()).sqlType).opaqueName);
      if (!owner) return;
      const auto *method = sqlServerTypeMethod(*owner, expression.name.back(), scoped);
      if (!method || expression.operands.size() != method->arity + (scoped ? 0u : 1u)) return;
      if (method->result == SqlServerMethodResult::LiteralType) return;
      type = sqlServerFixedMethodType(*method);
    } else {
      return;
    }
    try {
      expression.type = valueCategory(type);
      expression.sqlType = c.model.types.intern(std::move(type), c.options.limits.types);
    } catch (const std::length_error &error) {
      limit(error.what());
    }
  }

  struct SqlServerReceiverColumn {
    const ColumnDefinition *definition = nullptr;
    ColumnBinding binding;
    std::optional<SqlServerMethodOwner> owner;
    bool ambiguous = false;
  };

  SqlServerReceiverColumn sqlServerReceiverColumn(const Frame &frame, const ModelExpression &receiver,
                                                   const Frames &outer) const {
    SqlServerReceiverColumn result;
    const auto inspect = [&](const Frame &scope) {
      const auto found = lookup(scope, receiver);
      if (receiver.name.size() > 1 && !found.qualifier) return false;
      if (!found.complete) return true;
      for (const auto &binding : found.bindings) {
        const auto &column = scope.query->tables.at(binding.table).definition->columns.at(binding.column);
        const auto owner = column.sqlType ? sqlServerMethodOwner(column.sqlType->opaqueName) : std::nullopt;
        if (owner || found.bindings.size() == 1) {
          result = {&column, binding, owner, found.bindings.size() > 1};
        }
      }
      return found.qualifier || !found.bindings.empty();
    };
    if (!inspect(frame))
      for (auto it = outer.rbegin(); it != outer.rend(); ++it)
        if (inspect(*it)) break;
    return result;
  }

  void bindSqlServerXmlRowReceiver(ModelSelect &query, const ModelTable &table,
                                  ModelSqlServerTableFunction &function, const TableSource &syntax,
                                  const std::shared_ptr<const Shape> &shape, const Frames &outer) {
    ModelExpression receiver;
    receiver.kind = ExprKind::Name;
    receiver.origin = {syntax.range.begin, syntax.name[syntax.name.size() - 2].range.end};
    receiver.name.assign(table.name.begin(), std::prev(table.name.end()));
    for (auto it = syntax.name.begin(); it != std::prev(syntax.name.end()); ++it)
      receiver.nameQuoted.push_back(it->quoted);
    const auto column = sqlServerReceiverColumn({&query, function.argumentTables, shape}, receiver, outer);
    if (column.ambiguous && column.owner == SqlServerMethodOwner::Xml) {
      c.report(DiagnosticCode::AmbiguousColumn, receiver.origin, "ambiguous XML nodes method receiver column");
      return;
    }
    const bool routine = catalog && !catalog->findRoutines(names, table.name, false).empty();
    if (column.owner != SqlServerMethodOwner::Xml) {
      if (routine) return;
      if (column.definition && receiver.name.size() > 1 && column.definition->type != ValueType::Unknown)
        c.report(DiagnosticCode::InvalidQueryShape, receiver.origin, "the nodes method requires an XML receiver");
      else if (!query.tables.empty()) {
        Visible preceding;
        for (std::size_t i = 0; i < query.tables.size(); ++i) preceding.push_back(i);
        const auto available = sqlServerReceiverColumn({&query, preceding, shapeForTables(query, preceding)}, receiver, {});
        if (available.owner == SqlServerMethodOwner::Xml)
          c.report(DiagnosticCode::InvalidQueryShape, receiver.origin,
                   "the XML nodes receiver column must be visible in the APPLY input");
      }
      return;
    }
    if (identifier(c, syntax.name.back()) != "nodes") {
      if (!routine)
        c.report(DiagnosticCode::UnknownRoutine, syntax.name.back().range,
                 "XML table method nodes is case-sensitive");
      return;
    }
    if (routine) {
      c.report(DiagnosticCode::InvalidQueryShape, syntax.range,
               "ambiguous SQL Server row source matches both an XML nodes method and a user-defined function");
      return;
    }
    if (query.expressions.size() >= c.options.limits.nodes)
      limit("SQL Server XML row source expression limit exceeded");
    receiver.binding = column.binding;
    receiver.type = column.definition->type;
    try {
      receiver.sqlType = c.model.types.intern(*column.definition->sqlType, c.options.limits.types);
    } catch (const std::length_error &error) {
      limit(error.what());
    }
    function.kind = SqlServerRowFunction::XmlNodes;
    function.xmlReceiver = static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(receiver));
  }

  bool bindSqlServerColumnMethod(ModelSelect &query, ExprId id, SourceRange origin, const Visible &visible,
                                 const Frames &outer, const std::shared_ptr<const Shape> &shape) {
    auto &call = query.expressions[id];
    if (call.kind != ExprKind::Call) return false;
    ModelExpression receiver;
    receiver.kind = ExprKind::Name;
    receiver.origin = origin;
    receiver.name.assign(call.name.begin(), std::prev(call.name.end()));
    receiver.nameQuoted.assign(call.nameQuoted.begin(), std::prev(call.nameQuoted.end()));
    const bool qualified = receiver.name.size() > 1;
    const auto column = sqlServerReceiverColumn({&query, visible, shape}, receiver, outer);
    if (!column.definition) return false;
    if (!column.owner && (!qualified || column.definition->type == ValueType::Unknown ||
        std::none_of(sqlServerTypeMethods.begin(), sqlServerTypeMethods.end(), [&](const auto &method) {
          return !method.staticMethod && method.name == call.name.back();
        }))) return false;
    receiver.binding = column.binding;
    if (column.ambiguous) {
      c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous SQL Server method receiver column");
      return true;
    }
    const auto routines = catalog ? catalog->findRoutines(names, call.name, false) : std::vector<RoutineDefinition>{};
    if (!routines.empty()) {
      const auto *method = column.owner ? sqlServerTypeMethod(*column.owner, call.name.back(), false) : nullptr;
      if (!method || method->arity != call.argumentCount()) return false;
      c.report(DiagnosticCode::InvalidQueryShape, call.origin,
               "ambiguous SQL Server invocation matches both a column method and a user-defined function");
      return true;
    }
    if (call.distinct || call.window || call.withinGroup || call.aggregateInputOrder) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin,
               "SQL Server column methods do not accept aggregate or window clauses");
      return true;
    }
    if (query.expressions.size() >= c.options.limits.nodes)
      limit("SQL Server column method expression limit exceeded");
    receiver.type = column.definition->type;
    if (column.definition->sqlType)
      try {
        receiver.sqlType = c.model.types.intern(*column.definition->sqlType, c.options.limits.types);
      } catch (const std::length_error &error) {
        limit(error.what());
      }
    const auto receiverId = static_cast<ExprId>(query.expressions.size());
    call.kind = ExprKind::SqlServerTypeMethod;
    call.value = "column";
    call.name.erase(call.name.begin(), std::prev(call.name.end()));
    call.nameQuoted.erase(call.nameQuoted.begin(), std::prev(call.nameQuoted.end()));
    call.operands.insert(call.operands.begin(), receiverId);
    query.expressions.push_back(std::move(receiver));
    prepareSqlServerMethodType(query, query.expressions.at(id));
    return true;
  }

  void bindDb2iRecordNumber(ModelSelect &query, ModelExpression &expression,
                           const Visible &visible, const Frames &outer) {
    if (c.options.extension == SqlExtension::Db2ForISystem && expression.name.size() != 1) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Db2 for i system naming requires an unqualified RRN table designator");
      return;
    }
    const auto match = [&](const ModelSelect &owner, const Visible &relations) {
      for (const auto table : relations) {
        if (!matchesTable(owner, table, expression.name)) continue;
        if (expression.rowBinding) {
          expression.rowBinding.reset();
          c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                   "Db2 for i RRN table designator matches multiple row sources");
          return true;
        }
        expression.rowBinding = RowBinding{table, owner.id};
      }
      return expression.rowBinding.has_value();
    };
    if (match(query, visible)) return;
    for (auto scope = outer.rbegin(); scope != outer.rend(); ++scope)
      if (match(*scope->query, scope->visible)) return;
    c.report(DiagnosticCode::UnknownTable, expression.origin,
             "Db2 for i RRN argument is not a visible table designator");
  }

  void bind(ModelSelect &m, ExprId root, const Visible &visible,
            bool outputAlias, const Ctes &ctes, const Frames &outer,
            PendingExpressions &pending,
            std::shared_ptr<const Shape> shape, std::size_t expectedColumns = 1,
            bool inputFirst = false, bool nestedAliases = false,
            bool groupInputOnly = false, bool postgresGeneration = false,
            bool rowSourceCall = false, bool oracleOutputDestination = false) {
    if (!root)
      return;
    checkStop(c);
    if (outputAlias && bindAlias(m, m.expressions[root], visible, shape,
                                 inputFirst, groupInputOnly))
      return;
    struct BindingWork {
      ExprId expression;
      bool oracleProceduralIndex = false;
      bool oracleReturningColumn = false;
    };
    std::vector<BindingWork> work{{root}};
    std::vector<ExprId> compositeWork;
    std::vector<ExprId> oracleAccess;
    const bool postgresTypes = catalog && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresUserTypes);
    std::size_t visits = 0;
    while (!work.empty()) {
      if ((visits++ & 255u) == 0)
        checkStop(c);
      const auto [id, proceduralIndex, returningColumn] = work.back();
      work.pop_back();
      if (m.expressions[id].oracleMacroOperand || m.expressions[id].exasolLocalAlias) continue;
      if (!proceduralIndex && outputAlias && nestedAliases &&
          bindAlias(m, m.expressions[id], visible, shape, inputFirst, groupInputOnly))
        continue;
      const auto receiver = pending.sqlServerReceivers.find(id);
      const bool columnMethod = receiver != pending.sqlServerReceivers.end() &&
          (!rowSourceCall || id != root) && bindSqlServerColumnMethod(m, id, receiver->second, visible, outer, shape);
      auto &e = m.expressions[id];
      if (e.kind == ExprKind::Db2iRelativeRecordNumber) {
        bindDb2iRecordNumber(m, e, visible, outer);
        continue;
      }
      if (returningColumn) {
        // OLD/NEW qualify a SQL column, including one in a correlated
        // subquery. A lexical PL/SQL variable cannot provide a row version.
        e.localSymbol = 0;
        e.localRecord.reset();
        e.localRecordMember = false;
        e.localRecordMembers = 0;
        e.type = ValueType::Unknown;
      }
      const bool collectionSubscript = e.kind == ExprKind::Call && !e.oracleListAgg &&
          bindOracleCollectionSubscript(m, e, proceduralIndex || oracleOutputDestination);
      if (!collectionSubscript) bindOracleExceptionStatus(m, e);
      const auto boundReceiver = e.kind == ExprKind::SqlServerTypeMethod && e.value == "column" ? 1 : 0;
      const bool nestedIndex = e.kind == ExprKind::OracleNestedCollectionElement;
      for (std::size_t i = boundReceiver; i < e.operands.size(); ++i)
        work.push_back({e.operands[i], !returningColumn &&
                        (proceduralIndex || collectionSubscript || (nestedIndex && i == 1)),
                        e.kind == ExprKind::OracleReturningColumn});
      if (nestedIndex || e.kind == ExprKind::OracleRecordField) oracleAccess.push_back(id);
      if (postgresTypes && (e.kind == ExprKind::PostgresCompositeField || e.kind == ExprKind::Subscript ||
                            e.kind == ExprKind::ArrayConstructor))
        compositeWork.push_back(id);
      if (e.duckDbLambdaSymbol && e.name.size() > 1) {
        const auto qualifies = [&](const Frame &frame) {
          const auto match = lookup(frame, e);
          return match.qualifier && (!match.complete || !match.bindings.empty());
        };
        if (qualifies({&m, visible, shape}) || std::any_of(outer.begin(), outer.end(), qualifies))
          e.duckDbLambdaSymbol = 0;
      }
      const auto nested = pending.queries.find(id);
      if (nested != pending.queries.end()) {
        const auto astId = nested->second;
        pending.queries.erase(nested);
        auto frames = outer;
        frames.push_back({&m, visible, shape});
        e.query = run(c.ast.query(astId), ctes, std::move(frames));
        if (isMySqlDialect(c.dialect) && (e.kind == ExprKind::In || e.kind == ExprKind::Quantified)) {
          if (const auto limit = c.ast.query(astId).limit.count)
            c.report(DiagnosticCode::InvalidQueryShape, c.ast.expression(limit).range,
                     "MySQL-family IN/ALL/ANY/SOME subqueries do not allow a direct LIMIT");
        }
        auto result = output(c.model.queries[e.query - 1]);
        if (e.kind == ExprKind::OracleIteratorQuery) {
          std::set<std::string_view> fieldNames;
          for (const auto &field : result.columns) {
            checkStop(c);
            if (!field.name.empty() && !fieldNames.insert(field.name).second)
              c.report(DiagnosticCode::DuplicateAlias, e.origin,
                       "cursor SELECT requires distinct field names: " + field.name);
          }
          e.oracleIteratorRow = std::make_shared<const TableDefinition>(std::move(result));
          continue;
        }
        std::size_t arity=id==root?expectedColumns:1;
        if (e.kind==ExprKind::ArrayConstructor) arity=1;
        else if ((e.kind==ExprKind::In || e.kind==ExprKind::Quantified) && !e.operands.empty() &&
                 m.expressions[e.operands.front()].kind==ExprKind::Row)
          arity=m.expressions[e.operands.front()].operands.size();
        if (e.kind == ExprKind::CubridCollection) continue;
        const bool valueTable = c.model.queries.at(e.query - 1).googleSqlValueTable != nullptr;
        if (c.dialect != Dialect::CouchbaseSql && e.kind != ExprKind::Exists &&
            (valueTable ? arity != 1 : result.arityKnown && result.columns.size() != arity))
          c.report(DiagnosticCode::InvalidQueryShape,e.origin,e.kind==ExprKind::ArrayConstructor?
                   "ARRAY subquery must return one column":"scalar/IN subquery must return one column");
        if (!valueTable && result.columns.size() == 1) {
          if (e.kind == ExprKind::Subquery && c.dialect != Dialect::CouchbaseSql) e.type = result.columns[0].type;
          if (postgresTypes && (e.kind == ExprKind::Subquery || e.kind == ExprKind::ArrayConstructor))
            bindPostgresCompositeType(e, result.columns[0].sqlType.get(), e.kind == ExprKind::ArrayConstructor);
        }
      }
      const bool collectionMember =
          collectionSubscript ||
          ((e.kind == ExprKind::Name || e.kind == ExprKind::Call) && bindOracleCollectionMethod(m, e, visible, outer));
      if (e.postgresJson) {
        if (e.castType) e.type = typeCategory(e.castType->name, c.dialect);
        else if (e.postgresJson->function == PostgresJsonFunction::Exists) e.type = ValueType::Boolean;
        else if (e.postgresJson->function == PostgresJsonFunction::Value) e.type = ValueType::String;
      } else if (e.sqlServerFullText) {
        e.type = ValueType::Boolean;
      } else if (e.mySqlFullText) {
        e.type = ValueType::Decimal;
        e.routineKind = RoutineKind::Scalar;
        e.routineResolved = true;
      } else if (c.options.extension == SqlExtension::DuckDb && e.kind == ExprKind::Call &&
                 duckDbLambdaFunction(e.name)) {
        e.routineKind = RoutineKind::Scalar;
        e.routineResolved = true;
      } else if (e.kind == ExprKind::Call && !columnMethod && e.value != "KEYWORD" && !e.openGaussIncomingValue && !e.h2IncomingValue &&
                 !e.oracleListAgg && !e.mysqlGroupConcat && !e.duckDbColumns &&
                 !collectionMember) {
        std::shared_ptr<const std::vector<RoutineFormalParameter>> macroFormals;
        e.type = validateRoutine(e.name, e.argumentCount(), false, e.origin, &e, namedActuals(m, e.operands),
                                 false, &m, rowSourceCall && id == root,
                                 c.dialect == Dialect::Oracle ? &macroFormals : nullptr);
        if (macroFormals) bindOracleMacroOperands(m, e, *macroFormals, ctes);
      }
      // VACUUM's own expression scope has no source tables. Preserve SQLite's
      // optional double-quoted string fallback without changing its spelling.
      const bool quotedFilename = m.sqliteMaintenance && e.kind == ExprKind::Name && e.name.size() == 1 &&
          c.source.slice(e.origin).substr(0, 1) == "\"";
      if (proceduralIndex && !returningColumn && e.kind == ExprKind::Name && !collectionMember) {
        // The SQL compiler delegates the subscript expression to PL/SQL.
        // Even an identically named SQL column cannot stand in for a local.
        e.oracleProceduralIndex = true;
        if (!e.localSymbol && !e.oracleIteratorSymbol && (e.name.size() == 1 || (e.localRecord && e.localRecord->complete)))
          c.report(DiagnosticCode::UnknownColumn, e.origin,
                   "undeclared PL/SQL subscript identifier: " + e.name.back());
      } else if (!quotedFilename && !collectionMember && !bindSqliteBooleanName(m, e, visible, outer, shape) &&
          !(postgresGeneration && m.ddl && !postgresGenerationSystemColumn(*m.ddl, e).empty()) &&
          (e.kind == ExprKind::Name || e.kind == ExprKind::Star))
        bindName(m, e, visible, outer, shape, returningColumn);
      if (postgresTypes && e.binding) {
        const auto &binding = *e.binding;
        const ModelSelect *owner = &m;
        if (binding.scope != m.id) {
          const auto frame = std::find_if(outer.rbegin(), outer.rend(), [&](const auto &entry) {
            return entry.query->id == binding.scope;
          });
          owner = frame == outer.rend() ? nullptr : frame->query;
        }
        if (owner) {
          const auto &table = owner->tables.at(binding.table).definition;
          const auto *type = table && binding.column < table->columns.size()
              ? table->columns[binding.column].sqlType.get() : nullptr;
          bindPostgresCompositeType(e, type);
        }
      } else if (postgresTypes && e.localSymbol) {
        if (e.localRecordMember && e.localRecord && e.kind != ExprKind::Star) {
          const auto field = std::find_if(e.localRecord->columns.begin(), e.localRecord->columns.end(),
                                          [&](const auto &column) { return column.name == e.name.back(); });
          if (field != e.localRecord->columns.end()) bindPostgresCompositeType(e, field->sqlType.get());
        } else if (!e.localRecordMember) {
          const auto local = std::find_if(names.localSymbols().begin(), names.localSymbols().end(),
                                          [&](const auto &symbol) { return symbol.symbol == e.localSymbol; });
          if (local != names.localSymbols().end() && local->sqlType) {
            if (local->recordDefinition && !local->sqlType->arrayDimensions)
              setPostgresComposite(e, local->recordDefinition, *local->sqlType);
            else bindPostgresCompositeType(e, local->sqlType.get());
          }
        }
      }
    }
    for (auto it = compositeWork.rbegin(); it != compositeWork.rend(); ++it) {
      if ((visits++ & 255u) == 0) checkStop(c);
      bindPostgresCompositeExpression(m, m.expressions.at(*it));
    }
    for (auto it = oracleAccess.rbegin(); it != oracleAccess.rend(); ++it) {
      if ((visits++ & 255u) == 0) checkStop(c);
      bindOracleCollectionAccess(m, m.expressions.at(*it));
    }
  }
};
} // namespace
void lowerAndAnalyze(Compilation &c, const CatalogSnapshot *catalog,
                     const NameResolutionContext &initialNames) {
  auto names = initialNames;
  if (c.options.extension == SqlExtension::HighGoMySql) names.separateMySqlSchema = true;
  if (c.options.extension == SqlExtension::Db2ForISystem && names.schema.empty() && !names.db2SchemaUnknown)
    names.db2iLibraryLookup = true;
  if (c.dialect == Dialect::Druid && names.schema.empty()) names.schema = "druid";
  if (c.options.extension == SqlExtension::SpannerPostgres && names.schema.empty()) names.schema = "public";
  ScriptContext script(c.dialect, catalog, names);
  std::vector<QueryId> bindingOrder;
  Lowering lower(c, &script, names, bindingOrder);
  const bool describeEmbedded = c.dialect == Dialect::SQLServer &&
      c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::EmbeddedBatches;
  auto remainingEmbeddedBytes = std::min<std::size_t>(c.options.limits.sourceBytes, 192 * 1024);
  const auto initialExtension = c.options.extension;
  for (const auto &statement : c.statements) {
    const auto errors = c.diagnostics.size();
    const auto root = [&] {
      struct RestoreExtension {
        SqlExtension &active;
        SqlExtension initial;
        std::optional<RedshiftSuperSettings> &settings, initialSettings;
        ~RestoreExtension() {
          active = initial;
          settings = initialSettings;
        }
      } restoreExtension{c.options.extension, initialExtension, c.names.redshiftSuperSettings,
                         c.names.redshiftSuperSettings};
      c.options.extension = statement.h2ActiveMode.value_or(initialExtension);
      if (initialExtension == SqlExtension::Redshift)
        c.names.redshiftSuperSettings = script.namesAtStatement(names).redshiftSuperSettings;
      return lower.run(statement);
    }();
    c.model.roots.push_back(root);
    if (c.dialect == Dialect::Cubrid && c.diagnostics.size() == errors)
      validateCubrid(c, root, script);
    if (c.dialect == Dialect::CnosDb)
      validateCnosDbDdl(c, c.model.at(root - 1));
    if (c.dialect == Dialect::SqlAnywhere && c.diagnostics.size() == errors)
      validateSqlAnywhere(c, root, script);
    if (c.dialect == Dialect::KsqlDb && c.diagnostics.size() == errors)
      validateKsqlDb(c, root, script);
    if (c.options.extension == SqlExtension::AlloyDb && c.diagnostics.size() == errors)
      validateAlloyDbIndex(c, c.model.queries.at(root - 1));
    if (c.options.extension == SqlExtension::MySqlNdb && c.diagnostics.size() == errors)
      validateMySqlNdbDdl(c, c.model.queries.at(root - 1), script);
    if (c.dialect == Dialect::Netezza && c.diagnostics.size() == errors)
      validateNetezza(c, c.model.at(root - 1), script);
    if (isTimesTenFamily(c.options.extension) && c.diagnostics.size() == errors)
      validateTimesTen(c, c.model.at(root - 1));
    if (c.dialect == Dialect::VoltDb && c.diagnostics.size() == errors)
      validateVoltDb(c, root, script);
    if (c.dialect == Dialect::Pinot) {
      if (c.diagnostics.size() == errors) validatePinotRequest(c, root);
      if (c.diagnostics.size() != errors) script.endPinotRequest();
    }
    if (auto writes = lower.takeMySqlExpressionWrites()) {
      auto &query = c.model.queries.at(root - 1);
      if (query.ddl && query.ddl->object == ObjectKind::View)
        c.report(DiagnosticCode::InvalidQueryShape, writes->front().origin,
                 "a MySQL view definition cannot assign a user variable");
      query.mysqlExpressionWrites = std::move(writes);
    }
    if (c.options.describeSelectArity && c.statements.size() == 1 &&
        c.diagnostics.size() == errors)
      c.selectArity = lower.selectArity(root);
    if (c.dialect == Dialect::TiDB && c.diagnostics.size() == errors)
      validateTiDbTtlAmount(c, c.model.at(root - 1));
    if (c.dialect == Dialect::IoTDbTree && c.diagnostics.size() == errors)
      validateIoTDbTree(c, statement, c.model.at(root - 1));
    if (describeEmbedded && c.diagnostics.size() == errors) {
      auto &query = c.model.queries.at(root - 1);
      if (query.sqlServerExecute)
        query.sqlServerExecute->embeddedBatch = analyzeSqlServerDynamicBatch(c, query, &script, remainingEmbeddedBytes);
    }
    if (c.diagnostics.size() == errors)
      if (auto error = script.observe(c.model, root)) {
        c.report(error->code, error->range, error->message);
        if (error->code == DiagnosticCode::ResourceLimit)
          throw CompilationAborted{};
      }
  }
  validateModelSemantics(c, bindingOrder);
  inferSqlTypes(c, bindingOrder);
  if (c.dialect == Dialect::QuestDb) validateQuestDbTimeJoins(c, bindingOrder);
  if (c.dialect == Dialect::Db2 && c.options.extension == SqlExtension::None)
    validateDb2BusinessPortionTypes(c);
  if (c.options.extension == SqlExtension::FabricWarehouse)
    for (auto &query : c.model.queries) {
      checkStop(c);
      if (!query.source || !query.ddl || !query.ddl->fabricWarehouseTable) continue;
      auto source = lower.queryOutput(query.source);
      if (source) {
        validateFabricWarehouseTable(c, query, source.get());
        query.derivedTableDefinition = std::move(source);
      }
    }
  if (c.dialect == Dialect::CouchbaseSql) validateCouchbaseInserts(c);
  if (c.dialect == Dialect::Netezza) validateNetezzaTimeTravel(c);
  if (c.dialect == Dialect::Snowflake) validateSnowflakeSnapshotTypes(c);
  if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None) {
    std::size_t visited = 0;
    for (const auto &query : c.model.queries) {
      if (query.context.localSymbols().empty() && query.context.routines.empty()) continue;
      std::optional<std::unordered_map<std::uint32_t, const SqlType *>> collectionKeys;
      const auto checkIndexType = [&](const SqlType &key, ExprId argument) {
        const auto &index = query.expressions.at(argument);
        if (incompatibleOracleCollectionKey(key, c.model.types.get(index.sqlType)))
          c.report(DiagnosticCode::InvalidQueryShape, index.origin,
                   "index expression is incompatible with the Oracle collection index type");
      };
      const auto checkIndex = [&](std::uint32_t receiver, ExprId argument) {
        if (!collectionKeys) {
          auto &keys = collectionKeys.emplace();
          for (const auto &symbol : query.context.localSymbols()) {
            if ((++visited & 255u) == 0) checkStop(c);
            if (symbol.oracleCollection)
              keys.try_emplace(symbol.symbol, &symbol.oracleCollection->index);
          }
        }
        const auto key = collectionKeys->find(receiver);
        if (key != collectionKeys->end()) checkIndexType(*key->second, argument);
      };
      for (const auto &value : query.expressions) {
        if ((++visited & 255u) == 0) checkStop(c);
        if (value.oracleSubscriptReceiver)
          checkIndexType(value.oracleSubscriptReceiver->index, value.operands.back());
        else if (value.oracleCollectionMethod && !value.operands.empty())
          checkIndex(value.localSymbol, value.operands.front());
        if (value.oracleAssociativeIndex)
          for (const auto choice : value.operands) {
            const auto &element = query.expressions.at(choice);
            if (element.kind == ExprKind::OracleAssociativeChoice)
              checkIndexType(*value.oracleAssociativeIndex, element.operands.front());
            else if (element.oracleAssociativeIteration)
              validateOracleAssociativeIteration(c, query, element, value.oracleAssociativeIndex.get());
          }
      }
      if (query.oracleCollectionProcedure)
        for (auto argument : query.arguments) checkIndex(query.oracleCollectionProcedure->receiver, argument);
    }
  }
  if (c.options.describeQueryOutput && c.model.roots.size() == 1 && c.diagnostics.empty())
    c.queryOutput = lower.queryOutput(c.model.roots.front());
  if (c.dialect == Dialect::SQLServer && c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::Batch &&
      c.diagnostics.empty())
    c.sqlServerBatch = lower.sqlServerBatchResults();
}
} // namespace quesail::sql::compiler
