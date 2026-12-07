#include "navidog/database_sql.hpp"
#include "navidog/metadata_cache.hpp"
#include "postgres_type_metadata.hpp"
#include "sqlserver_type_metadata.hpp"
#include <algorithm>
#include <map>
#include <set>
namespace navidog {
sql::compiler::ServerVersionOptions compilerVersionsWithMetadata(
    sql::compiler::ServerVersionOptions versions, DatabaseKind kind, const QString &database,
    const MetadataSnapshotPtr &snapshot) {
  if (!snapshot || snapshot->driver != kind || snapshot->database != database || !snapshot->usable())
    return versions;
  if (kind == DatabaseKind::SQLServer) {
    if (!versions.sqlServerCompatibilityLevel)
      versions.sqlServerCompatibilityLevel = snapshot->sqlServerCompatibilityLevel;
    if (!versions.sqlServerCaseSensitiveIdentifiers)
      versions.sqlServerCaseSensitiveIdentifiers = snapshot->caseSensitive;
  } else if (kind == DatabaseKind::Db2) {
    if (!versions.db2Aggregates.largeAggregation)
      versions.db2Aggregates.largeAggregation = snapshot->db2Aggregates.largeAggregation;
    if (!versions.db2Aggregates.decimalMode)
      versions.db2Aggregates.decimalMode = snapshot->db2Aggregates.decimalMode;
  } else if (kind == DatabaseKind::H2 || kind == DatabaseKind::Trino || kind == DatabaseKind::Firebird ||
             kind == DatabaseKind::OpenGauss || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || kind == DatabaseKind::Exasol ||
             isDistributedPostgres(kind)) {
    if (kind == DatabaseKind::OpenGauss && !versions.openGaussMode)
      versions.openGaussMode = snapshot->openGaussMode;
    auto &selected = kind == DatabaseKind::OpenGauss ? versions.openGaussVersion : versions.nativeProductVersion;
    if (!selected || !selected->minor) {
      const auto actual = snapshot->compilerVersion ? snapshot->compilerVersion->release :
          compilerProductVersion(kind, snapshot->serverVersion);
      if (actual && (!selected || selected->major == actual->major)) selected = actual;
    }
  }
  return versions;
}
namespace {
std::optional<sql::compiler::Dialect> compilerDialect(DatabaseKind kind) {
  return compilerDialectFor(kind);
}
std::string indexKey(const std::string &kind, const std::string &schema,
                     const std::string &name) {
  return kind + std::to_string(schema.size()) + ":" + schema +
         std::to_string(name.size()) + ":" + name;
}
std::string packagedRoutineKey(const std::string &kind, const std::string &schema,
                               const std::string &package, const std::string &member) {
  return indexKey(kind, schema, indexKey("package", package, member));
}
bool ascii(std::string_view name) {
  for (unsigned char c : name)
    if (c >= 128)
      return false;
  return true;
}
std::string folded(std::string value) {
  for (auto &c : value)
    if (c >= 'A' && c <= 'Z')
      c += 32;
  return value;
}
sql::compiler::ValueType valueType(const QString &text, DatabaseKind kind) {
  using namespace sql::compiler;
  auto type = text.trimmed();
  // Do not match type fragments: point/interval are not integer types, and
  // an array of integers is not a scalar integer.
  if (type.contains('[') || type.contains(']'))
    return ValueType::Unknown;
  const auto parameters = type.indexOf('(');
  if (parameters >= 0)
    type = type.left(parameters).trimmed();
  for (const auto &suffix :
       {QStringLiteral(" unsigned"), QStringLiteral(" zerofill")})
    if (type.endsWith(suffix, Qt::CaseInsensitive))
      type.chop(suffix.size());
  return typeCategory({type.trimmed().toStdString()},
                      compilerDialect(kind).value_or(Dialect::PostgreSQL));
}
} // namespace
void prepareMetadataTypeFacts(MetadataSnapshot &snapshot,const Cancellation &cancel) {
  snapshot.lookup.reset();
  snapshot.typeFacts.clear();
  snapshot.compilerVersion.reset();
  if (snapshot.driver == DatabaseKind::H2 || snapshot.driver == DatabaseKind::Trino ||
      snapshot.driver == DatabaseKind::Firebird ||
      snapshot.driver == DatabaseKind::OpenGauss || isDistributedPostgres(snapshot.driver))
    snapshot.compilerVersion = MetadataProductVersion{compilerProductVersion(snapshot.driver, snapshot.serverVersion)};
  const auto profile = compilerProfileFor(snapshot.driver);
  if (!profile) return;
  std::set<std::string> attempted;
  std::size_t bytes = 0;
  const auto prepare = [&](const QString &nativeType) {
    if (cancel && cancel->load()) return false;
    const auto name = nativeType.toStdString();
    if (name.empty() || name.size() > 4096 || attempted.count(name)) return true;
    if (attempted.size() >= 512) return false;
    attempted.insert(name);
    try {
      if (auto type = sql::compiler::catalogTypeFromText(*profile, name)) {
        sql::compiler::TypeContext measure;
        measure.intern(*type);
        bytes += 2 * name.size() + measure.accountedBytes();
        if (bytes > 2 * 1024 * 1024) return false;
        snapshot.typeFacts.emplace(name, std::move(*type));
      }
    } catch (const std::exception &) { /* Optional type enrichment never disables names/columns. */ }
    return true;
  };
  for (const auto &object : snapshot.objects)
    for (const auto &column : object.columns)
      if (!prepare(column.type)) return;
  for (const auto &object : snapshot.objects)
    for (const auto &column : object.resultColumns)
      if (!prepare(column.type)) return;
  // Table/parameter types have priority within the same bounded dictionary.
  for (const auto &object : snapshot.objects)
    if ((object.kind == "function" || object.kind == "package_function") && !prepare(object.type)) return;
}
struct MetadataLookupIndex {
  QVector<MetadataObject> objects;
  DatabaseKind driver;
  bool caseSensitive;
  std::map<std::string,std::shared_ptr<const sql::compiler::SqlType>> types;
  std::unordered_map<std::string,std::vector<std::size_t>> names;
  std::unordered_map<std::string,std::vector<std::size_t>> relationObjects;
  std::unordered_map<std::size_t, std::shared_ptr<const sql::compiler::PostgresTypeDefinition>> postgresTypes;
  std::unordered_map<std::size_t, std::shared_ptr<const sql::compiler::TableDefinition>> sqlServerTableTypes;
};
MetadataCatalog::MetadataCatalog(MetadataSnapshotPtr snapshot, QVector<MetadataSnapshotPtr> related)
    : snapshot_(std::move(snapshot)), related_(std::move(related)) {
  if (!snapshot_ || snapshot_->invalidated)
    return;
  const auto matches=[&](const auto &index) {
    return index && index->driver==snapshot_->driver && index->caseSensitive==snapshot_->caseSensitive &&
        index->objects.constData()==snapshot_->objects.constData() &&
        index->objects.size()==snapshot_->objects.size();
  };
  lookup_=std::atomic_load(&snapshot_->lookup.index_);
  if (matches(lookup_)) return;
  auto lookup=std::make_shared<MetadataLookupIndex>();
  // Sharing the Qt array keeps its identity alive. Editing the snapshot
  // before republication detaches it, so a new reader sees a new index.
  lookup->objects=snapshot_->objects;
  lookup->driver=snapshot_->driver;
  lookup->caseSensitive=snapshot_->caseSensitive;
  for (const auto &type:snapshot_->typeFacts)
    lookup->types.emplace(type.first,std::make_shared<const sql::compiler::SqlType>(type.second));
  lookup->names.reserve(std::size_t(snapshot_->objects.size()));
  for (int i = 0; i < snapshot_->objects.size(); ++i) {
    const auto &o = snapshot_->objects[i];
    const auto kind = o.kind == "view" || o.kind=="materializedView" ? "table" : o.kind.toStdString();
    const auto schema = normalized(o.schema.toStdString());
    const auto name = kind != "table" && kind != "sequence" && isMySqlFamily(snapshot_->driver)
        ? folded(o.name.toStdString()) : normalized(o.name.toStdString());
    const auto key = o.packageName.isEmpty() ? indexKey(kind, schema, name)
        : packagedRoutineKey(kind, schema, normalized(o.packageName.toStdString()), name);
    lookup->names[key].push_back(std::size_t(i));
    if ((kind == "index" || kind == "statistic") && !o.type.isEmpty())
      lookup->relationObjects[indexKey(kind, schema, normalized(o.type.toStdString()))].push_back(std::size_t(i));
    if (!snapshot_->verified || kind != "type") continue;
    using namespace sql::compiler;
    if (lookup->driver == DatabaseKind::SQLServer && o.type == metadata_detail::sqlServerTableType) {
      auto table = std::make_shared<TableDefinition>();
      table->kind = ObjectKind::Type;
      table->database = o.database.toStdString();
      table->schema = o.schema.toStdString();
      table->name = o.name.toStdString();
      table->complete = table->arityKnown = !o.columns.isEmpty();
      table->columns.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        ColumnDefinition field{column.name.toStdString(), valueType(column.type, lookup->driver)};
        if (const auto type = lookup->types.find(column.type.toStdString()); type != lookup->types.end()) {
          auto fact = std::make_shared<SqlType>(*type->second);
          if (column.mode == metadata_detail::sqlServerTableTypeNotNull)
            fact->nullability = Nullability::NotNull;
          else if (column.mode == metadata_detail::sqlServerTableTypeNullable)
            fact->nullability = Nullability::Nullable;
          field.sqlType = std::move(fact);
        }
        field.nonNullKnown = column.mode == metadata_detail::sqlServerTableTypeNotNull;
        table->columns.push_back(std::move(field));
      }
      lookup->sqlServerTableTypes.emplace(i, std::move(table));
    } else if (o.type == metadata_detail::postgresComposite) {
      auto record = std::make_shared<TableDefinition>();
      record->kind = ObjectKind::Type;
      record->database = o.database.toStdString();
      record->schema = o.schema.toStdString();
      record->name = o.name.toStdString();
      record->columns.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        ColumnDefinition field{column.name.toStdString(), valueType(column.type, snapshot_->driver)};
        if (const auto type = lookup->types.find(column.type.toStdString()); type != lookup->types.end())
          field.sqlType = type->second;
        record->columns.push_back(std::move(field));
      }
      auto type = std::make_shared<PostgresTypeDefinition>();
      type->composite = std::move(record);
      lookup->postgresTypes.emplace(i, std::move(type));
    } else if (o.type == metadata_detail::postgresEnum) {
      auto labels = std::make_shared<std::vector<PostgresEnumLabel>>();
      labels->reserve(o.columns.size());
      auto type = std::make_shared<PostgresTypeDefinition>();
      type->enumValues.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        labels->push_back({column.name.toStdString(), {}});
        type->enumValues.insert(labels->back().value);
      }
      type->enumeration = std::move(labels);
      lookup->postgresTypes.emplace(i, std::move(type));
    }
  }
  // Publish the entire immutable index together. Concurrent workers use
  // the one that wins publication and never observe partially built names.
  std::shared_ptr<const MetadataLookupIndex> built=std::move(lookup);
  if (!std::atomic_compare_exchange_strong(&snapshot_->lookup.index_,&lookup_,built) && matches(lookup_))
    return;
  lookup_=std::move(built);
}
MetadataSnapshotPtr MetadataCatalog::relatedSnapshot(std::string_view database) const {
  if (database.empty() || (snapshot_ && database == snapshot_->database.toStdString()))
    return {};
  for (const auto &alternate : related_) {
    if (!alternate || alternate->invalidated || database != alternate->database.toStdString()) continue;
    if (snapshot_ && (alternate->profileId != snapshot_->profileId ||
                     alternate->identity != snapshot_->identity || alternate->driver != snapshot_->driver))
      continue;
    return alternate;
  }
  return {};
}
MetadataSnapshotPtr MetadataCatalog::relatedSnapshot(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if ((isMySqlDialect(ctx.dialect) && name.size() == 2) ||
      (ctx.dialect == Dialect::SQLServer && name.size() == 3))
    return relatedSnapshot(name.front());
  if (ctx.dialect == Dialect::Informix)
    return relatedSnapshot(ctx.database);
  return {};
}
const std::vector<std::size_t> *MetadataCatalog::relationObjectsFor(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    const std::string &kind) const {
  if (!lookup_ || !current()) return nullptr;
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto schemaKey = normalized(schema);
    const auto tableKey = normalized(name.back());
    const auto relation = lookup_->names.find(indexKey("table", schemaKey, tableKey));
    if (relation == lookup_->names.end()) continue;
    const auto &object = snapshot_->objects[int(relation->second.front())];
    if (object.kind != "table" && !(snapshot_->driver == DatabaseKind::SQLServer && object.kind == "view")) break;
    const auto found = lookup_->relationObjects.find(indexKey(kind, schemaKey, tableKey));
    return found == lookup_->relationObjects.end() ? nullptr : &found->second;
  }
  return nullptr;
}
std::vector<std::string> MetadataCatalog::listTableIndexes(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    std::size_t limit) const {
  return listRelationObjects(ctx, name, limit, "index");
}
std::vector<std::string> MetadataCatalog::listTableStatistics(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    std::size_t limit) const {
  return listRelationObjects(ctx, name, limit, "statistic");
}
std::vector<std::string> MetadataCatalog::listRelationObjects(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    std::size_t limit, const std::string &kind) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).listRelationObjects(scope, name, limit, kind);
  }
  std::vector<std::string> objects;
  if (const auto *ids = relationObjectsFor(ctx, name, kind))
    for (const auto id : *ids) {
      if (objects.size() >= limit) break;
      objects.push_back(snapshot_->objects[int(id)].name.toStdString());
    }
  return objects;
}
std::vector<std::string> MetadataCatalog::tableIndexKeys(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name, std::string_view index) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).tableIndexKeys(scope, name, index);
  }
  if (const auto *ids = relationObjectsFor(ctx, name, "index"))
    for (const auto id : *ids) {
      const auto &object = snapshot_->objects[int(id)];
      if (!columnNameEquals(object.name.toStdString(), index)) continue;
      std::vector<std::string> keys;
      for (const auto &column : object.columns) {
        if (column.ordinal != int(keys.size()) + 1 || column.name.isEmpty()) return {};
        keys.push_back(column.name.toStdString());
      }
      return keys;
    }
  return {};
}
std::vector<sql::compiler::CatalogObjectDefinition>
MetadataCatalog::listObjects(const sql::compiler::NameResolutionContext &ctx,
    sql::compiler::CatalogObjectKind kind,std::size_t limit) const {
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).listObjects(ctx, kind, limit);
  using K=sql::compiler::CatalogObjectKind;
  static const std::map<K,QString> kinds={{K::Database,"database"},{K::Schema,"schema"},{K::Index,"index"},
    {K::Sequence,"sequence"},{K::Trigger,"trigger"},{K::Type,"type"},{K::Synonym,"synonym"},
    {K::Package,"package"},{K::Event,"event"},{K::Statistic,"statistic"},{K::DatabaseLink,"databaseLink"},
    {K::ForeignDataWrapper,"foreignDataWrapper"},{K::ForeignServer,"foreignServer"},{K::EventTrigger,"eventTrigger"},
    {K::TableGroup,"tableGroup"}};
  std::vector<sql::compiler::CatalogObjectDefinition> out;
  if (!snapshot_ || snapshot_->invalidated) return out;
  const bool trinoCatalogs = isTrinoFamily(snapshot_->driver) && kind == K::Database;
  if (!trinoCatalogs && ctx.database != snapshot_->database.toStdString()) return out;
  auto found=kinds.find(kind);if(found==kinds.end())return out;
  for(const auto &o:snapshot_->objects) {
    if(out.size()>=limit)break;
    if(o.kind!=found->second)continue;
    const bool composite = kind == K::Type && o.type == metadata_detail::postgresComposite;
    const bool enumeration = kind == K::Type && o.type == metadata_detail::postgresEnum;
    const bool tableType = kind == K::Type && o.type == metadata_detail::sqlServerTableType;
    out.push_back({kind,o.database.toStdString(),o.schema.toStdString(),o.name.toStdString(),
                   composite || enumeration || tableType || kind == K::Sequence ? std::string{} : o.type.toStdString(),
                   composite ? "composite type" : enumeration ? "enumeration" :
                   tableType ? "SQL Server table type" : kind == K::Sequence ? o.type.toStdString() : ""});
    out.back().comment = o.comments.toStdString();
  }
  return out;
}
std::optional<sql::compiler::SqlType> MetadataCatalog::findMariaDbSequenceType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (ctx.dialect != Dialect::MariaDB || name.empty() || name.size() > 2) return {};
  const auto &database = name.size() == 2 ? name.front() : ctx.database;
  if (auto alternate = relatedSnapshot(database))
    return MetadataCatalog(std::move(alternate)).findMariaDbSequenceType(ctx, name);
  if (!lookup_ || !current() || snapshot_->driver != DatabaseKind::MariaDB ||
      normalized(database) != normalized(snapshot_->database.toStdString())) return {};
  const auto found = lookup_->names.find(indexKey("sequence", normalized(database), normalized(name.back())));
  if (found == lookup_->names.end()) return {};
  const auto &object = snapshot_->objects[int(found->second.front())];
  if (object.type.isEmpty()) return {};
  return catalogTypeFromText(Dialect::MariaDB, object.type.toStdString());
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findOracleSynonym(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (!lookup_ || !current() || snapshot_->driver != DatabaseKind::Oracle ||
      ctx.database != snapshot_->database.toStdString() || name.empty() || name.size() > 2) return {};
  const auto &owner = name.size() == 2 ? name.front() : ctx.schema;
  const auto found = lookup_->names.find(indexKey("synonym", owner, name.back()));
  if (found == lookup_->names.end()) return {};
  const auto &object = snapshot_->objects[int(found->second.front())];
  CatalogObjectDefinition result{CatalogObjectKind::Synonym, ctx.database, owner, name.back(), {}, "Oracle synonym"};
  if (object.oracleSynonym) {
    const auto &target = *object.oracleSynonym;
    result.oracleSynonym = std::make_shared<OracleSynonymReference>(OracleSynonymReference{
        {target.schema.toStdString(), target.name.toStdString()}, target.remote});
  }
  return result;
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findPostgresType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (!lookup_ || !current() || ctx.dialect != Dialect::PostgreSQL ||
      (ctx.postgresSearchPathUnknown && name.size() == 1)) return {};
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto found = lookup_->names.find(indexKey("type", normalized(schema), normalized(name.back())));
    if (found == lookup_->names.end()) continue;
    const auto id = found->second.front();
    const auto &object = snapshot_->objects[int(id)];
    CatalogObjectDefinition result{CatalogObjectKind::Type, ctx.database, schema, object.name.toStdString(),
                                   {}, {}};
    if (const auto shape = lookup_->postgresTypes.find(id); shape != lookup_->postgresTypes.end()) {
      result.postgresType = shape->second;
      result.detail = result.postgresType->composite ? "composite type" : "enumeration";
    }
    return result;
  }
  return {};
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findSqlServerType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (ctx.dialect != Dialect::SQLServer || name.empty() || name.size() > 2) return {};
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).findSqlServerType(ctx, name);
  if (!lookup_ || !current() || snapshot_->driver != DatabaseKind::SQLServer ||
      normalized(ctx.database) != normalized(snapshot_->database.toStdString())) return {};
  const auto find = [&](const std::string &schema) -> const std::vector<std::size_t> * {
    const auto entry = lookup_->names.find(indexKey("type", normalized(schema), normalized(name.back())));
    return entry == lookup_->names.end() ? nullptr : &entry->second;
  };
  const auto object = [&](const std::vector<std::size_t> &ids) {
    const auto id = ids.front();
    const auto &source = snapshot_->objects[int(id)];
    CatalogObjectDefinition result{CatalogObjectKind::Type, source.database.toStdString(),
                                   source.schema.toStdString(), source.name.toStdString()};
    if (const auto found = lookup_->sqlServerTableTypes.find(id); found != lookup_->sqlServerTableTypes.end())
      result.sqlServerTableType = found->second;
    return result;
  };
  if (name.size() == 2) {
    const auto *ids = find(name.front());
    return ids ? std::optional{object(*ids)} : std::nullopt;
  }
  for (const auto &schema : snapshot_->searchPath)
    if (const auto *ids = find(schema.toStdString())) return object(*ids);
  return {};
}
std::vector<sql::compiler::TableDefinition>
MetadataCatalog::listRelations(const sql::compiler::NameResolutionContext &ctx,
                               std::size_t limit) const {
  return matchingRelations(ctx,limit,{});
}
std::vector<sql::compiler::TableDefinition>
MetadataCatalog::matchingRelations(const sql::compiler::NameResolutionContext &ctx,std::size_t limit,
                                   const sql::compiler::RelationNameFilter &accept) const {
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).matchingRelations(ctx, limit, accept);
  std::vector<sql::compiler::TableDefinition> out;
  if (!snapshot_ || snapshot_->invalidated ||
      ctx.database != snapshot_->database.toStdString())
    return out;
  for (const auto &o : snapshot_->objects) {
    if (out.size() >= limit)
      break;
    if (o.kind != "table" && o.kind != "view" && o.kind != "materializedView")
      continue;
    sql::compiler::TableDefinition t;
    t.database = o.database.toStdString();
    t.schema = o.schema.toStdString();
    t.name = o.name.toStdString();
    t.comment = o.comments.toStdString();
    t.kind = o.kind == "table"  ? sql::compiler::ObjectKind::Table
             : o.kind == "view" ? sql::compiler::ObjectKind::View
                                : sql::compiler::ObjectKind::MaterializedView;
    if (accept && !accept(t.database,t.schema,t.name,t.kind)) continue;
    t.complete = snapshot_->columnsComplete;
    t.arityKnown = t.complete;
    if (usesNativePostgres(snapshot_->driver) && o.kind == "table" && o.type == "foreign table")
      t.postgresForeignServer = std::string{};
    out.push_back(std::move(t));
  }
  return out;
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::listRoutines(const sql::compiler::NameResolutionContext &ctx,
                              bool procedure, std::size_t limit) const {
  return matchingRoutines(ctx,procedure,limit,{});
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::matchingRoutines(const sql::compiler::NameResolutionContext &ctx,
                                  bool procedure,std::size_t limit,
                                  const sql::compiler::RoutineNameFilter &accept) const {
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).matchingRoutines(ctx, procedure, limit, accept);
  std::vector<sql::compiler::RoutineDefinition> out;
  if (!snapshot_ || snapshot_->invalidated ||
      ctx.database != snapshot_->database.toStdString())
    return out;
  for (const auto &o : snapshot_->objects) {
    if (out.size() >= limit)
      break;
    if (o.kind != (procedure ? "procedure" : "function") &&
        o.kind != (procedure ? "package_procedure" : "package_function"))
      continue;
    auto database=o.database.toStdString(),schema=o.schema.toStdString(),name=o.name.toStdString();
    auto package = o.packageName.toStdString();
    if (accept && !accept(database, schema, package, name)) continue;
    auto &routine = out.emplace_back(sql::compiler::RoutineDefinition{std::move(database), std::move(schema),
                   std::move(name), std::size_t(o.minArgs),
                   std::size_t(o.maxArgs), procedure, o.variadic,
                   valueType(o.type, snapshot_->driver),o.routineKind,o.volatility});
    routine.packageName = std::move(package);
    routine.comment = o.comments.toStdString();
    routine.oracleSqlMacro = o.oracleSqlMacro;
  }
  return out;
}
std::string MetadataCatalog::normalized(const std::string &value) const {
  return snapshot_ && !snapshot_->caseSensitive ? folded(value) : value;
}
bool MetadataCatalog::relationNameEquals(std::string_view a,
                                         std::string_view b) const {
  return normalized(std::string(a)) == normalized(std::string(b));
}
bool MetadataCatalog::columnNameEquals(std::string_view a,
                                       std::string_view b) const {
  const bool insensitive = snapshot_ && (isMySqlFamily(snapshot_->driver) ||
                                         !snapshot_->caseSensitive);
  return insensitive ? folded(std::string(a)) == folded(std::string(b))
                     : a == b;
}
std::vector<std::string> MetadataCatalog::resolvedSchemas(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (!snapshot_ || name.empty() || name.size() > 3 ||
      ctx.database != snapshot_->database.toStdString())
    return {};
  if (name.size() == 3 && name[0] != snapshot_->database.toStdString())
    return {};
  if (name.size() > 1) {
    const auto schema = name[name.size() - 2];
    if (isMySqlFamily(snapshot_->driver) &&
        schema != snapshot_->database.toStdString())
      return {};
    return {schema};
  }
  if (ctx.dialect == sql::compiler::Dialect::Db2) {
    if (ctx.db2SchemaUnknown) return {};
    if (!ctx.schema.empty()) return {ctx.schema};
  }
  if (ctx.dialect == sql::compiler::Dialect::Oracle && !ctx.schema.empty()) return {ctx.schema};
  std::vector<std::string> result;
  for (const auto &p : snapshot_->searchPath)
    result.push_back(p.toStdString());
  return result;
}
std::optional<sql::compiler::TableDefinition>
MetadataCatalog::findTable(const sql::compiler::NameResolutionContext &ctx,
                           const std::vector<std::string> &name) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).findTable(scope, name);
  }
  if (!snapshot_ || !snapshot_->usable())
    return {};
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto found = lookup_->names.find(
        indexKey("table", normalized(schema), normalized(name.back())));
    if (found == lookup_->names.end())
      continue;
    const auto &object = snapshot_->objects[int(found->second.front())];
    sql::compiler::TableDefinition table;
    table.database = object.database.toStdString();
    table.schema = object.schema.toStdString();
    table.name = object.name.toStdString();
    table.comment = object.comments.toStdString();
    table.kind = object.kind == "view" ? sql::compiler::ObjectKind::View
                 : object.kind == "materializedView"
                     ? sql::compiler::ObjectKind::MaterializedView
                     : sql::compiler::ObjectKind::Table;
    table.kindKnown = !isTrinoFamily(snapshot_->driver) || table.kind != sql::compiler::ObjectKind::Table ||
                      !object.type.isEmpty();
    if (snapshot_->driver == DatabaseKind::Dameng && !object.damengGeneratedColumn.isEmpty())
      table.damengGeneratedColumn = {object.damengGeneratedColumn.toStdString(), object.damengGeneratedKind};
    if (snapshot_->driver == DatabaseKind::HsqlDb && table.kind == sql::compiler::ObjectKind::Table &&
        object.hsqlDbPeriod) {
      using namespace sql::compiler;
      const auto &period = *object.hsqlDbPeriod;
      auto temporal = std::make_shared<HsqlDbTemporalCatalog>();
      temporal->versioned = period.versioned;
      temporal->periodKnown = !period.versioned || !period.start.isEmpty();
      if (!period.start.isEmpty())
        temporal->period = BasicHsqlDbPeriod<std::string>{period.start.toStdString(), period.end.toStdString(), {}, {}, {}};
      table.hsqlDbTemporal = std::move(temporal);
    }
    table.complete = snapshot_->columnsComplete;
    table.arityKnown = snapshot_->columnsComplete;
    if (usesNativePostgres(snapshot_->driver) && object.kind == "table" && object.type == "foreign table")
      table.postgresForeignServer = std::string{};
    table.noDescendantsKnown = object.noDescendantsKnown && object.kind == "table";
    table.rowSecurityDisabledKnown = object.rowSecurityDisabledKnown && object.kind == "table";
    for (const auto &column : object.columns) {
      sql::compiler::ColumnDefinition definition{column.name.toStdString(),valueType(column.type,snapshot_->driver)};
      definition.comment = column.comments.toStdString();
      definition.nonNullKnown = object.kind == "table" && (column.nonNullKnown ||
          (table.damengGeneratedColumn && definition.name == table.damengGeneratedColumn->name));
      definition.postgresGenerated = column.postgresGenerated;
      if (snapshot_->driver == DatabaseKind::Derby && object.kind == "table") {
        definition.derbyGeneratedExpression = column.derbyGeneration == DerbyColumnGeneration::Expression;
        definition.derbyIdentityAlways = column.derbyGeneration == DerbyColumnGeneration::IdentityAlways;
      }
      definition.hidden = column.hidden;
      if(auto type=lookup_->types.find(column.type.toStdString());type!=lookup_->types.end())definition.sqlType=type->second;
      if (table.hsqlDbTemporal && table.hsqlDbTemporal->period) {
        using sql::compiler::HsqlDbRowBoundary;
        const auto &period = *table.hsqlDbTemporal->period;
        if (definition.name == period.start) definition.hsqlDbBoundary = HsqlDbRowBoundary::Start;
        else if (definition.name == period.end) definition.hsqlDbBoundary = HsqlDbRowBoundary::End;
      }
      table.columns.push_back(std::move(definition));
      if ((isMySqlFamily(snapshot_->driver) || !snapshot_->caseSensitive) &&
          !ascii(column.name.toStdString()))
        table.complete = false;
    }
    if (table.complete && object.kind == "table") {
      for (const auto &name : object.primaryKey) {
        const auto spelling = name.toStdString();
        const auto field = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &column) {
          return column.nonNullKnown && column.name == spelling;
        });
        if (field == table.columns.end()) break;
        table.primaryKey.push_back(field->name);
      }
      table.primaryKeyKnown = !table.primaryKey.empty() && table.primaryKey.size() == std::size_t(object.primaryKey.size());
      if (!table.primaryKeyKnown) table.primaryKey.clear();
      if (snapshot_->driver==DatabaseKind::PostgreSQL) {
        for (const auto &key:object.strictUniqueKeys) {
          std::vector<std::string> columns;
          for (const auto &name:key) {
            const auto spelling=name.toStdString();
            const auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto &candidate) {
              return candidate.name==spelling && candidate.nonNullKnown;
            });
            if (column==table.columns.end()) break;
            columns.push_back(column->name);
          }
          if (!columns.empty() && columns.size()==std::size_t(key.size()))
            table.strictUniqueKeys.push_back(std::move(columns));
        }
      }
    }
    return table;
  }
  return {};
}
bool MetadataCatalog::tableLookupComplete(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).tableLookupComplete(scope, name);
  }
  if (snapshot_ && usesOracleSql(snapshot_->driver))
    return false; // Synonyms / database links need their own resolution layer.
  if (!snapshot_ || !snapshot_->usable() || !snapshot_->tablesComplete)
    return false;
  if (!snapshot_->caseSensitive)
    for (const auto &part : name)
      if (!ascii(part))
        return false;
  const auto schemas = resolvedSchemas(ctx, name);
  if (schemas.empty())
    return false;
  for (const auto &schema : schemas) {
    bool known = snapshot_->searchPath.contains(QString::fromStdString(schema));
    if (!known)
      for (const auto &object : snapshot_->objects)
        if (object.schema.toStdString() == schema &&
            (ctx.dialect != sql::compiler::Dialect::Db2 || object.kind == "table" ||
             object.kind == "view" || object.kind == "materializedView")) {
          known = true;
          break;
        }
    if (!known)
      return false;
  }
  return true;
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::findRoutines(const sql::compiler::NameResolutionContext &ctx,
                              const std::vector<std::string> &name,
                              bool procedure) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).findRoutines(scope, name, procedure);
  }
  std::vector<sql::compiler::RoutineDefinition> result;
  if (!snapshot_ || !snapshot_->usable() || name.empty() ||
      ctx.database != snapshot_->database.toStdString())
    return result;
  const auto append = [&](const std::string &key) {
    const auto found = lookup_->names.find(key);
    if (found == lookup_->names.end()) return;
    for (auto id : found->second) {
      using namespace sql::compiler;
      const auto &o = snapshot_->objects[int(id)];
      RoutineDefinition routine{o.database.toStdString(), o.schema.toStdString(),
                                o.name.toStdString(),
                                std::size_t(std::max(0, o.minArgs)),
                                std::size_t(std::max(0, o.maxArgs)), procedure,
                                o.variadic, valueType(o.type, snapshot_->driver), o.routineKind, o.volatility};
      routine.packageName = o.packageName.toStdString();
      routine.comment = o.comments.toStdString();
      routine.oracleSqlMacro = o.oracleSqlMacro;
      const auto driver = snapshot_->driver;
      if (usesNativePostgres(driver) || usesOracleSql(driver) || driver == DatabaseKind::SQLServer ||
          driver == DatabaseKind::Firebird) {
        auto formals = std::make_shared<std::vector<RoutineFormalParameter>>();
        int defaults = std::max(0, o.maxArgs - o.minArgs - int(o.variadic));
        for (auto column = o.columns.crbegin(); column != o.columns.crend(); ++column) {
          if (!procedure && usesNativePostgres(driver) && !column->input) continue;
          const bool readOnly = driver == DatabaseKind::SQLServer && column->mode == "READONLY";
          bool hasDefault = column->hasDefault || (procedure && readOnly);
          if (usesNativePostgres(driver) && column->input && !column->variadic && defaults) {
            hasDefault = true;
            --defaults;
          }
          auto name = column->name.toStdString();
          if (driver == DatabaseKind::SQLServer && !name.empty() && name.front() == '@')
            name.erase(0, 1);
          auto &formal = formals->emplace_back(RoutineFormalParameter{std::move(name), hasDefault, column->variadic,
                              driver != DatabaseKind::SQLServer || hasDefault,
                              column->type.toStdString(), !column->input});
          if (readOnly) {
            formal.sqlServerReadOnly = true;
            const auto native = lookup_->types.find(formal.typeName);
            if (native != lookup_->types.end())
              if (const auto type = findSqlServerType(ctx, native->second->opaqueName))
                formal.sqlServerTableType = type->sqlServerTableType;
          }
          if (routine.oracleSqlMacro) {
            if (formal.typeName == "DBMS_TF.TABLE_T") formal.oracleMacroOperand = OracleMacroOperandKind::Relation;
            if (formal.typeName == "DBMS_TF.COLUMNS_T") formal.oracleMacroOperand = OracleMacroOperandKind::ColumnNames;
          }
        }
        if (formals->size() == routine.maxArguments && (!usesNativePostgres(driver) || defaults == 0)) {
          std::reverse(formals->begin(), formals->end());
          routine.parameters = std::move(formals);
        }
      }
      if (!procedure && (o.routineKind != RoutineKind::TableFunction || usesNativePostgres(driver))) {
        auto type = lookup_->types.find(o.type.toStdString());
        if (type != lookup_->types.end() && type->second->family != TypeFamily::Unknown &&
            type->second->opaqueName.empty())
          routine.sqlType = type->second;
      }
      const bool firebirdProcedure = procedure && driver == DatabaseKind::Firebird;
      if (firebirdProcedure || (!procedure && !o.resultColumns.isEmpty() &&
          (o.routineKind == RoutineKind::TableFunction || usesNativePostgres(driver)))) {
        auto output = std::make_shared<TableDefinition>();
        output->database = routine.database;
        output->schema = routine.schema;
        output->name = routine.name;
        for (const auto &column : o.resultColumns) {
          auto &field = output->columns.emplace_back(ColumnDefinition{
              column.name.toStdString(), valueType(column.type, snapshot_->driver)});
          if (const auto type = lookup_->types.find(column.type.toStdString()); type != lookup_->types.end())
            field.sqlType = type->second;
          if (!snapshot_->caseSensitive && !ascii(field.name)) output->complete = false;
        }
        routine.tableResult = std::move(output);
      }
      result.push_back(std::move(routine));
    }
  };
  if (snapshot_->driver == DatabaseKind::Firebird) {
    if (name.size() == 1)
      append(indexKey(procedure ? "procedure" : "function", {}, normalized(name.back())));
    else if (name.size() == 2)
      append(packagedRoutineKey(procedure ? "package_procedure" : "package_function", {},
                               normalized(name.front()), normalized(name.back())));
    return result;
  }
  if (snapshot_->routinesComplete)
    for (const auto &schema : resolvedSchemas(ctx, name))
      append(indexKey(procedure ? "procedure" : "function", normalized(schema),
               isMySqlFamily(snapshot_->driver) ? folded(name.back()) : normalized(name.back())));
  if (usesOracleSql(snapshot_->driver) && (name.size() == 2 || name.size() == 3)) {
    auto owner = name.size() == 3 ? name[0] : ctx.schema;
    if (owner.empty() && !snapshot_->searchPath.isEmpty()) owner = snapshot_->searchPath.front().toStdString();
    if (!owner.empty())
      append(packagedRoutineKey(procedure ? "package_procedure" : "package_function", normalized(owner),
                           normalized(name[name.size() - 2]), normalized(name.back())));
  }
  return result;
}
bool MetadataCatalog::routineLookupComplete(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name, bool procedure) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).routineLookupComplete(scope, name, procedure);
  }
  if (snapshot_ && snapshot_->driver == DatabaseKind::Firebird)
    return snapshot_->usable() && snapshot_->routinesComplete && ctx.database == snapshot_->database.toStdString() &&
           !name.empty() && name.size() <= 2 && (procedure || name.size() == 2);
  // An unqualified unknown function may be built in, an extension or a synonym.
  return snapshot_ && snapshot_->routinesComplete &&
         (procedure || name.size() > 1) && tableLookupComplete(ctx, name);
}
} // namespace navidog
