#include "parser.hpp"
#include "oracle_partition.hpp"

#include <algorithm>
namespace quesail::sql::compiler {
std::size_t typeSyntaxBytes(const BasicTypeSpec<std::vector<std::string>> &syntax) {
  std::size_t bytes=sizeof(syntax)+syntax.nameQuoted.size();
  for(const auto &name:syntax.name)bytes+=sizeof(name)+name.size();
  for(const auto &argument:syntax.arguments)bytes+=sizeof(argument)+argument.value.size();
  for(const auto &modifier:syntax.modifiers)bytes+=sizeof(modifier)+modifier.size();
  if(syntax.lengthSemantics)bytes+=syntax.lengthSemantics->size();
  if(syntax.intervalType)bytes+=sizeof(IntervalSpec);
  if (syntax.sqlServerXml) {
    bytes += sizeof(*syntax.sqlServerXml);
    for (const auto &part : syntax.sqlServerXml->collection) bytes += sizeof(part) + part.size();
  }
  if (syntax.structured) {
    bytes += sizeof(*syntax.structured);
    for (const auto &field : syntax.structured->fields) bytes += typeSyntaxBytes(field);
    for (const auto &name : syntax.structured->names)
      for (const auto &part : name) bytes += sizeof(part) + part.size();
  }
  return bytes;
}
BasicTypeSpec<std::vector<std::string>> lowerTypeSpec(const Compilation &c,const BasicTypeSpec<QualifiedName> &t) {
  BasicTypeSpec<std::vector<std::string>> out;
  for(const auto &part:t.name) {
    out.name.push_back(canonicalIdentifier(c.dialect,c.ast.identifier(part.identifier),part.quoted));
    out.nameQuoted.push_back(part.quoted);
  }
  out.arguments=t.arguments;out.modifiers=t.modifiers;out.lengthSemantics=t.lengthSemantics;
  out.intervalType=t.intervalType;out.arrayDimensions=t.arrayDimensions;out.h2ArrayCardinalities=t.h2ArrayCardinalities;out.origin=t.origin;out.anchor=t.anchor;
  out.firebirdArrayBounds = t.firebirdArrayBounds;
  out.firebirdLegacyFloatPrecision = t.firebirdLegacyFloatPrecision;
  if (t.sqlServerXml) {
    auto xml = std::make_shared<BasicSqlServerXmlType<std::vector<std::string>>>();
    xml->mode = t.sqlServerXml->mode;
    for (const auto &part : t.sqlServerXml->collection)
      xml->collection.push_back(canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted));
    out.sqlServerXml = std::move(xml);
  }
  if (t.structured) {
    using Structured = BasicTypeSpec<std::vector<std::string>>::Structured;
    auto structure = std::make_shared<Structured>();
    structure->kind = t.structured->kind;
    for (const auto &field : t.structured->fields)
      structure->fields.push_back(lowerTypeSpec(c, field));
    for (const auto &name : t.structured->names) {
      auto &parts = structure->names.emplace_back();
      for (const auto &part : name)
        parts.push_back(canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted));
    }
    out.structured = std::move(structure);
  }
  return out;
}
void collectDdlExpressions(const DdlSyntax &d, std::vector<ExprId> &work) {
  if (d.couchbaseNamespace) work.push_back(d.couchbaseNamespace->options);
  if (d.couchbaseIndex) {
    const auto &index = *d.couchbaseIndex;
    work.push_back(index.options);
    work.insert(work.end(), index.hashPartitionKeys.begin(), index.hashPartitionKeys.end());
    for (const auto &entry : index.build)
      if (const auto *value = std::get_if<ExprId>(&entry.value)) work.push_back(*value);
  }
  auto constraint = [&](const auto &k) { work.push_back(k.check); };
  const auto partitionValues = [&](const auto &definitions) {
    for (const auto &definition : definitions)
      for (const auto &tuple : definition.values)
        for (const auto &value : tuple) work.push_back(value.expression);
  };
  const auto partitionExpressions = [&](const auto &partition) {
    if (!partition) return;
    work.push_back(partition->keyExpression);
    if (partition->subpartition) work.push_back(partition->subpartition->keyExpression);
    partitionValues(partition->definitions);
  };
  const auto indexKeys = [&](const auto &index) {
    if (index.polarDbX) partitionExpressions(index.polarDbX->partition);
    work.push_back(index.predicate);
    for (const auto &key : index.keys) {
      work.push_back(key.expression);
      work.push_back(key.prefixLength);
    }
  };
  auto column = [&](const auto &col) {
    work.push_back(col.defaultValue);
    work.push_back(col.generated);
    work.push_back(col.identityStart);
    work.push_back(col.identityIncrement);
    if (col.auroraDsqlIdentity)
      for (const auto &[kind, option] : col.auroraDsqlIdentity->identityOptions)
        work.push_back(option);
    for (const auto &k : col.constraints)
      constraint(k);
  };
  for (const auto &col : d.definitions)
    column(col);
  if (d.tdengineSubtable)
    work.insert(work.end(), d.tdengineSubtable->values.begin(), d.tdengineSubtable->values.end());
  for (const auto &tag : d.tdengineTags) column(tag);
  if (d.kwDbTimeSeriesTable)
    for (const auto &tag : d.kwDbTimeSeriesTable->tags) column(tag);
  if (d.mppLayout) work.push_back(d.mppLayout->segmentation);
  if (d.transwarpLayout)
    for (const auto &partition : d.transwarpLayout->partitionColumns) column(partition);
  if (d.sunDbLayout)
    for (const auto &shard : d.sunDbLayout->shards)
      work.insert(work.end(), shard.values.begin(), shard.values.end());
  if (d.goldenDistribution)
    for (const auto &shard : d.goldenDistribution->shards)
      work.insert(work.end(), shard.bound.begin(), shard.bound.end());
  if (d.xuguPartitions) {
    const auto &partition = *d.xuguPartitions;
    const auto collect = [&](const auto &level) {
      for (const auto &entry : level.entries)
        work.insert(work.end(), entry.values.begin(), entry.values.end());
    };
    collect(partition.primary);
    if (partition.secondary) collect(*partition.secondary);
  }
  if (d.gbase8sLayout && d.gbase8sLayout->fragmentation)
    for (const auto &entry : d.gbase8sLayout->fragmentation->entries)
      work.push_back(entry.predicate);
  if (d.risingWaveWatermark) work.push_back(d.risingWaveWatermark->expression);
  if (d.flinkLayout && d.flinkLayout->watermark) work.push_back(d.flinkLayout->watermark->expression);
  if (d.phoenixLayout)
    work.insert(work.end(), d.phoenixLayout->splitPoints.begin(), d.phoenixLayout->splitPoints.end());
  if (d.lakehouseLayout) {
    const auto &layout = *d.lakehouseLayout;
    work.insert(work.end(), layout.clustering.begin(), layout.clustering.end());
    work.insert(work.end(), layout.partitionExpressions.begin(), layout.partitionExpressions.end());
  }
  if (d.yellowbrickLayout)
    for (const auto &partition : d.yellowbrickLayout->partitions) {
      work.push_back(partition.start);
      work.push_back(partition.end);
      work.push_back(partition.step);
    }
  if (d.athenaPartitionChange)
    for (const auto &partition : d.athenaPartitionChange->partitions)
      for (const auto &key : partition.keys) work.push_back(key.value);
  if (d.trino) {
    work.push_back(d.trino->gracePeriod);
    for (const auto &property : d.trino->properties) work.push_back(property.value);
    for (const auto &column : d.trino->columnProperties)
      for (const auto &property : column.second) work.push_back(property.value);
  }
  for (const auto &k : d.constraints)
    constraint(k);
  for (const auto &a : d.actions) {
    work.push_back(a.value);
    if (a.column)
      column(*a.column);
    if (a.constraint)
      constraint(*a.constraint);
    if (a.index) indexKeys(*a.index);
  }
  for (const auto &key : d.keys) {
    work.push_back(key.expression);
    work.push_back(key.prefixLength);
  }
  if (d.oracleDomainIndex) {
    for (const auto column : d.oracleDomainIndex->filterColumns) work.push_back(column);
    for (const auto &order : d.oracleDomainIndex->orderColumns) work.push_back(order.column);
  }
  for (const auto &point : d.yugabyteSplitPoints)
    for (const auto &bound : point.bounds) work.push_back(bound.expression);
  for (const auto &index:d.tableIndexes) indexKeys(index);
  for (const auto &option : d.sequenceOptions)
    work.push_back(option.second);
  partitionExpressions(d.partition);
  if (d.polarDbXIndex) partitionExpressions(d.polarDbXIndex->partition);
  if (d.partitionOperation) partitionValues(d.partitionOperation->definitions);
  if (d.oraclePartition)
    visitOraclePartitionExpressions(*d.oraclePartition, [&](ExprId expression) { work.push_back(expression); });
  if (d.oraclePartitionOperation)
    visitOraclePartitionOperationExpressions(*d.oraclePartitionOperation, [&](ExprId expression) { work.push_back(expression); });
  if (d.postgresPartition)
    for (const auto &key : d.postgresPartition->keys) work.push_back(key.expression);
  if (d.postgresPartitionLink && d.postgresPartitionLink->bounds) {
    const auto &bounds = *d.postgresPartitionLink->bounds;
    for (const auto &datum : bounds.lower) work.push_back(datum.expression);
    for (const auto &datum : bounds.upper) work.push_back(datum.expression);
  }
  if (d.fireboltTable) {
    work.insert(work.end(), d.fireboltTable->partitions.begin(), d.fireboltTable->partitions.end());
    for (const auto &option : d.fireboltTable->options) work.push_back(option.expression);
  }
  if (d.synapseTable && d.synapseTable->partition)
    for (const auto bound : d.synapseTable->partition->boundaries) work.push_back(bound);
  if (d.crateTable)
    for (const auto &setting : d.crateTable->settings) work.push_back(setting.expression);
  if (d.ydbTable)
    for (const auto &setting : d.ydbTable->settings) work.push_back(setting.expression);
  if (d.monetDbTable) work.push_back(d.monetDbTable->key);
  if (d.monetDbLink) {
    work.push_back(d.monetDbLink->lower);
    work.push_back(d.monetDbLink->upper);
    work.insert(work.end(), d.monetDbLink->values.begin(), d.monetDbLink->values.end());
  }
  if (d.sqlServerAlterIndex) work.push_back(d.sqlServerAlterIndex->partition);
  work.push_back(d.predicate);
  work.push_back(d.commentValue);
  if (d.duckDbMacro)
    for (const auto &parameter : d.duckDbMacro->parameters)
      work.push_back(parameter.defaultValue);
  if (d.verticaProjection) {
    work.push_back(d.verticaProjection->lower);
    work.push_back(d.verticaProjection->upper);
  }
  if (d.snowflakeClone && d.snowflakeClone->snapshot)
    work.push_back(d.snowflakeClone->snapshot->value);
  if (d.tiDbTtl) {
    if (d.tiDbTtl->rule) work.push_back(d.tiDbTtl->rule->amount);
    work.push_back(d.tiDbTtl->jobInterval);
  }
}
ModelDdl lowerDdl(const Compilation &c, StatementKind kind, const DdlSyntax &in,
                  const std::unordered_map<ExprId, ExprId> &ids) {
  auto id = [&](ExprId e) { return ids.at(e); };
  auto name = [&](const NamePart &p) {
    const bool preserveQuotedCase = p.quoted && (c.options.extension != SqlExtension::Redshift ||
        (c.names.redshiftSuperSettings && c.names.redshiftSuperSettings->caseSensitiveIdentifiers));
    return canonicalIdentifier(c.dialect, c.ast.identifier(p.identifier),
                               preserveQuotedCase);
  };
  auto qualified = [&](const QualifiedName &parts) {
    std::vector<std::string> result;
    for (const auto &p : parts)
      result.push_back(name(p));
    return result;
  };
  auto type = [&](const BasicTypeSpec<QualifiedName> &t) { return lowerTypeSpec(c,t); };
  auto constraint = [&](const BasicConstraint<NamePart, QualifiedName> &k) {
    BasicConstraint<std::string, std::vector<std::string>> out;
    out.kind = k.kind;
    if (k.name)
      out.name = name(*k.name);
    for (const auto &col : k.columns)
      out.columns.push_back(name(col));
    for (const auto &col : k.referencedColumns)
      out.referencedColumns.push_back(name(col));
    out.referencedTable = qualified(k.referencedTable);
    out.check = id(k.check);
    out.onDelete = k.onDelete;
    out.onUpdate = k.onUpdate;
    out.deferrable = k.deferrable;
    out.initiallyDeferred = k.initiallyDeferred;
    out.notEnforced = k.notEnforced;
    out.voltAssumeUnique = k.voltAssumeUnique;
    out.cqlPartitionCount = k.cqlPartitionCount;
    out.clustering = k.clustering;
    out.sqlServerKeyDescending = k.sqlServerKeyDescending;
    out.sqlServerHashBuckets = k.sqlServerHashBuckets;
    out.sqlServerIgnoreDuplicateKeys = k.sqlServerIgnoreDuplicateKeys;
    out.ignitePrimaryKey = k.ignitePrimaryKey;
    out.spannerKeyDescending = k.spannerKeyDescending;
    out.yugabyteKeyOrder = k.yugabyteKeyOrder;
    if (const auto &syntax = k.postgres) {
      auto details = std::make_shared<BasicPgConstraintDetails<std::string>>();
      details->withoutOverlaps = syntax->withoutOverlaps;
      details->period = syntax->period;
      details->referencedPeriod = syntax->referencedPeriod;
      details->nullsNotDistinct = syntax->nullsNotDistinct;
      details->match = syntax->match;
      for (const auto &column : syntax->includedColumns) details->includedColumns.push_back(name(column));
      out.postgres = std::move(details);
    }
    if (k.auroraDsql) {
      auto options = std::make_shared<BasicAuroraDsqlConstraint<std::string>>();
      options->notValid = k.auroraDsql->notValid;
      if (k.auroraDsql->usingIndex) options->usingIndex = name(*k.auroraDsql->usingIndex);
      for (const auto &column : k.auroraDsql->deleteActionColumns)
        options->deleteActionColumns.push_back(name(column));
      out.auroraDsql = std::move(options);
    }
    out.origin = k.origin;
    return out;
  };
  const auto auroraSequence = [&](const auto &source) {
    auto result = std::make_shared<BasicAuroraDsqlSequence<std::vector<std::string>>>();
    result->explicitBigint = source.explicitBigint;
    if (source.ownedBy) result->ownedBy = qualified(*source.ownedBy);
    result->identitySequenceName = qualified(source.identitySequenceName);
    for (const auto &[kind, option] : source.identityOptions)
      result->identityOptions.emplace_back(kind, id(option));
    result->origin = source.origin;
    return result;
  };
  auto column = [&](const BasicColumnSpec<NamePart, QualifiedName> &col) {
    BasicColumnSpec<std::string, std::vector<std::string>> out;
    out.name = name(col.name);
    out.type = type(col.type);
    out.nullable = col.nullable;
    out.visibility = col.visibility;
    out.cnosDbCodec = col.cnosDbCodec;
    out.cnosDbRole = col.cnosDbRole;
    out.iotDbRole = col.iotDbRole;
    out.manticoreText = col.manticoreText;
    out.vastbaseCompression = col.vastbaseCompression;
    out.flinkMetadata = col.flinkMetadata;
    out.singleStoreSeriesTimestamp = col.singleStoreSeriesTimestamp;
    out.cqlStatic = col.cqlStatic;
    out.crateIndex = col.crateIndex;
    out.pinot = col.pinot;
    out.mppEncoding = col.mppEncoding;
    out.fireboltCompression = col.fireboltCompression;
    if (!out.manticoreText && c.options.extension == SqlExtension::ManticoreSearch && out.type.name.size() == 1) {
      const auto family = asciiUpper(out.type.name.front());
      if (family == "TEXT") out.manticoreText = ManticoreTextProperties{true, true, false};
      else if (family == "STRING") out.manticoreText = ManticoreTextProperties{false, false, true};
    }
    out.nullabilityOrigin=col.nullabilityOrigin;
    out.defaultValue = id(col.defaultValue);
    out.defaultParenthesized = col.defaultParenthesized;
    out.generated = id(col.generated);
    out.identityStart = id(col.identityStart);
    out.identityIncrement = id(col.identityIncrement);
    out.identityCycle = col.identityCycle;
    out.identity = col.identity;
    out.hsqlDbBoundary = col.hsqlDbBoundary;
    out.sqlAnywhereNumbering = col.sqlAnywhereNumbering;
    out.sapIqCardinality = col.sapIqCardinality;
    out.auroraDsqlStorage = col.auroraDsqlStorage;
    out.db2iSystemColumn = col.db2iSystemColumn;
    if (col.auroraDsqlIdentity) out.auroraDsqlIdentity = auroraSequence(*col.auroraDsqlIdentity);
    out.ksqlColumn = col.ksqlColumn;
    out.autoRandom = col.autoRandom;
    out.stored = col.stored;
    out.collation = qualified(col.collation);
    out.characterSet = qualified(col.characterSet);
    out.comment = col.comment;
    out.commentOrigin = col.commentOrigin;
    out.mysqlNdbBlob = col.mysqlNdbBlob;
    out.mysqlNdbStorage = col.mysqlNdbStorage;
    out.postgresForeignOptions = col.postgresForeignOptions;
    for (const auto &k : col.constraints)
      out.constraints.push_back(constraint(k));
    out.origin = col.origin;
    return out;
  };
  ModelDdl out;
  out.object = in.object;
  if (in.verticaProjection) {
    const auto &written = *in.verticaProjection;
    auto projection = std::make_shared<BasicVerticaProjection<std::string>>();
    projection->action = written.action;
    projection->kind = written.kind;
    projection->segmentation = written.segmentation;
    projection->offset = written.offset;
    projection->ksafe = written.ksafe;
    projection->ksafeWritten = written.ksafeWritten;
    projection->lower = id(written.lower);
    projection->upper = id(written.upper);
    projection->origin = written.origin;
    if (written.rename) projection->rename = name(*written.rename);
    for (const auto &column : written.columns)
      projection->columns.push_back({name(column.name), column.encoding, column.accessRank,
                                     column.storageGroup, column.origin});
    out.verticaProjection = std::move(projection);
  }
  out.db2iObject = in.db2iObject;
  out.db2zTable = in.db2zTable;
  out.mysqlAlterDirectives = in.mysqlAlterDirectives;
  out.name = qualified(in.name);
  out.edbTableRowIds = in.edbTableRowIds;
  if (in.hsqlDbTemporal) {
    const auto &written = *in.hsqlDbTemporal;
    auto temporal = std::make_shared<BasicHsqlDbTemporal<std::string>>();
    temporal->operation = written.operation;
    temporal->versioned = written.versioned;
    temporal->dropBehavior = written.dropBehavior;
    temporal->origin = written.origin;
    temporal->versioningOrigin = written.versioningOrigin;
    if (written.period) {
      const auto &period = *written.period;
      temporal->period = {name(period.start), name(period.end), period.startOrigin, period.endOrigin, period.origin};
    }
    out.hsqlDbTemporal = std::move(temporal);
  }
  if (in.db2BusinessPeriod) {
    const auto &period = *in.db2BusinessPeriod;
    out.db2BusinessPeriod = BasicDb2BusinessPeriod<std::string>{name(period.start), name(period.end), period.origin};
  }
  if (in.postgresForeignTable) {
    auto table = std::make_shared<BasicPgForeignTable<std::string, std::vector<std::string>>>();
    if (in.postgresForeignTable->server) table->server = name(*in.postgresForeignTable->server);
    for (const auto &parent : in.postgresForeignTable->parents)
      table->parents.push_back(qualified(parent));
    table->options = in.postgresForeignTable->options;
    out.postgresForeignTable = std::move(table);
  }
  out.indexedTable = qualified(in.indexedTable);
  if (in.sqlServerAlterIndex) {
    auto alteration = std::make_shared<SqlServerAlterIndex>(*in.sqlServerAlterIndex);
    alteration->partition = id(alteration->partition);
    out.sqlServerAlterIndex = std::move(alteration);
  }
  out.likeTable = qualified(in.likeTable);
  out.indexMethod = qualified(in.indexMethod);
  out.mysqlIndexMethod = in.mysqlIndexMethod;
  out.mysqlIndexComment = in.mysqlIndexComment;
  if (in.virtualTable) {
    auto module = std::make_shared<BasicVirtualTable<std::string>>();
    module->module = name(in.virtualTable->module);
    module->argumentList = in.virtualTable->argumentList;
    module->arguments = in.virtualTable->arguments;
    out.virtualTable = std::move(module);
  }
  for (const auto &n : in.names)
    out.names.push_back(qualified(n));
  for (const auto &pair : in.renames)
    out.renames.push_back({qualified(pair.first), qualified(pair.second)});
  for (const auto &n : in.columns)
    out.columns.push_back(name(n));
  for (const auto &n : in.includeColumns)
    out.includeColumns.push_back(name(n));
  out.cnosDbDatabaseOptions = in.cnosDbDatabaseOptions;
  if (c.dialect == Dialect::CnosDb && in.object == ObjectKind::Table && !in.definitions.empty()) {
    // The storage engine exposes the implicit time column before tags and fields.
    auto &time = out.definitions.emplace_back();
    time.name = "time";
    time.type.name = {"TIMESTAMP"};
    time.nullable = false;
    time.cnosDbRole = CnosDbColumnRole::Time;
    for (const auto &tag : in.cnosDbTags) {
      out.cnosDbTags.push_back(name(tag));
      auto &column = out.definitions.emplace_back();
      column.name = out.cnosDbTags.back();
      column.type.name = {"STRING"};
      column.cnosDbRole = CnosDbColumnRole::Tag;
      column.origin = tag.range;
    }
  }
  if (c.dialect == Dialect::IoTDbTable && kind == StatementKind::Create && in.object == ObjectKind::Table &&
      std::none_of(in.definitions.begin(), in.definitions.end(),
                   [](const auto &entry) { return entry.iotDbRole == IoTDbColumnRole::Time; })) {
    auto &time = out.definitions.emplace_back();
    time.name = "time";
    time.type.name = {"timestamp"};
    time.nullable = false;
    time.iotDbRole = IoTDbColumnRole::Time;
  }
  for (const auto &col : in.definitions) {
    auto &entry = out.definitions.emplace_back(column(col));
    if (c.dialect == Dialect::CnosDb) entry.cnosDbRole = CnosDbColumnRole::Field;
    if (c.dialect == Dialect::IoTDbTable && !entry.iotDbRole)
      entry.iotDbRole = IoTDbColumnRole::Field;
  }
  out.tdengineSuperTable = in.tdengineSuperTable;
  out.iotDbTtl = in.iotDbTtl;
  for (const auto &tag : in.tdengineTags) out.tdengineTags.push_back(column(tag));
  if (in.tdengineSubtable) {
    const auto &source = *in.tdengineSubtable;
    auto &target = out.tdengineSubtable.emplace();
    for (const auto &col : source.columns) target.columns.push_back(name(col));
    for (const auto value : source.values) target.values.push_back(id(value));
    target.origin = source.origin;
  }
  if (in.questDbTable) {
    auto &layout = out.questDbTable.emplace();
    if (in.questDbTable->timestamp) layout.timestamp = name(*in.questDbTable->timestamp);
    layout.partition = in.questDbTable->partition;
    layout.partitionRange = in.questDbTable->partitionRange;
  }
  for (const auto &k : in.constraints)
    out.constraints.push_back(constraint(k));
  const auto lowerSpecialIndex = [&](const auto &index) -> std::optional<BasicMySqlSpecialIndex<std::string>> {
    if (!index) return {};
    BasicMySqlSpecialIndex<std::string> result{index->kind, {}, index->origin};
    if (index->parser) result.parser = name(*index->parser);
    return result;
  };
  const auto lowerPartitions = [&](const auto &input, auto &output) {
    for (const auto &in : input) {
      auto &definition = output.emplace_back();
      definition.name = name(in.name);
      definition.origin = in.origin;
      if (in.engine) definition.engine = name(*in.engine);
      definition.comment = in.comment;
      definition.values = in.values;
      for (auto &tuple : definition.values)
        for (auto &value : tuple) value.expression = id(value.expression);
      for (const auto &child : in.subpartitions) {
        auto &sub = definition.subpartitions.emplace_back();
        sub.name = name(child.name);
        if (child.engine) sub.engine = name(*child.engine);
        sub.comment = child.comment;
        sub.origin = child.origin;
      }
    }
  };
  const auto lowerPartition = [&](const auto &source) {
    BasicTablePartition<std::string> partition;
    partition.origin = source.origin;
    partition.method = source.method;
    partition.linear = source.linear;
    partition.columnList = source.columnList;
    partition.keyExpression = id(source.keyExpression);
    partition.count = source.count;
    partition.algorithm = source.algorithm;
    for (const auto &column : source.columns) partition.columns.push_back(name(column));
    if (source.subpartition) {
      const auto &input = *source.subpartition;
      auto &sub = partition.subpartition.emplace();
      sub.method = input.method;
      sub.linear = input.linear;
      sub.keyExpression = id(input.keyExpression);
      sub.count = input.count;
      sub.algorithm = input.algorithm;
      sub.origin = input.origin;
      for (const auto &column : input.columns) sub.columns.push_back(name(column));
    }
    lowerPartitions(source.definitions, partition.definitions);
    return partition;
  };
  const auto lowerDrds = [&](const auto &source) {
    BasicDrdsLayout<std::string> layout;
    const auto lowerRule = [&](const auto &rule) {
      BasicDrdsPartitionRule<std::string> result;
      result.algorithm = rule.algorithm;
      for (const auto &column : rule.columns) result.columns.push_back(name(column));
      result.columnOrigins = rule.columnOrigins;
      result.argument = rule.argument;
      result.origin = rule.origin;
      return result;
    };
    if (source.database) layout.database = lowerRule(*source.database);
    if (source.table) layout.table = lowerRule(*source.table);
    layout.tablePartitions = source.tablePartitions;
    layout.locality = source.locality;
    return layout;
  };
  const auto lowerDistributedIndex = [&](const auto &source) -> std::shared_ptr<const BasicPolarDbXIndex<std::string>> {
    if (!source) return {};
    auto index = std::make_shared<BasicPolarDbXIndex<std::string>>();
    index->kind = source->kind;
    index->coveringColumns = qualified(source->coveringColumns);
    index->coveringOrigins = source->coveringOrigins;
    if (source->partition) index->partition = lowerPartition(*source->partition);
    if (source->drds) index->drds = lowerDrds(*source->drds);
    index->origin = source->origin;
    return index;
  };
  const auto lowerTableIndex = [&](const auto &index) {
    BasicTableIndex<std::string> result;
    if (index.name) result.name = name(*index.name);
    result.unique = index.unique;
    result.global = index.global;
    result.polarDbX = lowerDistributedIndex(index.polarDbX);
    result.method = index.method;
    result.origin = index.origin;
    result.mysqlSpecialIndex = lowerSpecialIndex(index.mysqlSpecialIndex);
    if (index.ydb) {
      auto options = std::make_shared<BasicYdbIndexOptions<std::string>>();
      options->asynchronous = index.ydb->asynchronous;
      options->nameOrigin = index.ydb->nameOrigin;
      options->keyColumns = qualified(index.ydb->keyColumns);
      options->keyOrigins = index.ydb->keyOrigins;
      options->coveredColumns = qualified(index.ydb->coveredColumns);
      options->coveredOrigins = index.ydb->coveredOrigins;
      result.ydb = std::move(options);
    }
    result.visibility = index.visibility;
    result.predicate = id(index.predicate);
    result.comment = index.comment;
    for (auto key : index.keys) {
      key.expression = id(key.expression);
      key.prefixLength = id(key.prefixLength);
      result.keys.push_back(std::move(key));
    }
    return result;
  };
  for (const auto &a : in.actions) {
    BasicAlterAction<std::string, std::vector<std::string>> action;
    action.kind = a.kind;
    if (a.name)
      action.name = name(*a.name);
    if (a.newName)
      action.newName = name(*a.newName);
    if (a.column)
      action.column = column(*a.column);
    if (a.constraint)
      action.constraint = constraint(*a.constraint);
    if (a.type)
      action.type = type(*a.type);
    if (a.index)
      action.index = lowerTableIndex(*a.index);
    action.indexVisibility = a.indexVisibility;
    action.cnosDbCodec = a.cnosDbCodec;
    action.columnVisibility = a.columnVisibility;
    action.auroraDsqlStorage = a.auroraDsqlStorage;
    action.auroraDsqlDeferrable = a.auroraDsqlDeferrable;
    action.auroraDsqlInitiallyDeferred = a.auroraDsqlInitiallyDeferred;
    action.fireMode = a.fireMode;
    action.triggerSelector = a.triggerSelector;
    action.replicaIdentity = a.replicaIdentity;
    action.postgresForeignOptions = a.postgresForeignOptions;
    action.value = id(a.value);
    action.defaultParenthesized = a.defaultParenthesized;
    action.nullable = a.nullable;
    action.dropBehavior = a.dropBehavior;
    action.ifExists = a.ifExists;
    action.ifNotExists = a.ifNotExists;
    action.origin = a.origin;
    out.actions.push_back(std::move(action));
  }
  const auto lowerIndexOptions = [&](const auto &input, auto &output) {
    for (const auto &option : input) output.push_back({qualified(option.name), option.argument});
  };
  for (const auto &key : in.keys) {
    auto &lowered = out.keys.emplace_back();
    static_cast<IndexElement &>(lowered) = key;
    lowered.expression = id(key.expression);
    lowered.prefixLength = id(key.prefixLength);
    lowered.collation = qualified(key.collation);
    lowered.operatorClass = qualified(key.operatorClass);
    lowered.collationOrigin = key.collationOrigin;
    lowered.yugabyteOrder = key.yugabyteOrder;
    lowered.yugabyteOrderOrigin = key.yugabyteOrderOrigin;
    lowered.yugabyteHashGroupSize = key.yugabyteHashGroupSize;
    lowerIndexOptions(key.operatorClassOptions, lowered.operatorClassOptions);
  }
  lowerIndexOptions(in.postgresIndexStorage, out.postgresIndexStorage);
  out.postgresIndexNullsDistinct = in.postgresIndexNullsDistinct;
  out.postgresIndexConcurrently = in.postgresIndexConcurrently;
  out.postgresAlterScope = in.postgresAlterScope;
  out.postgresRefresh = in.postgresRefresh;
  const auto lowerOraclePartitionDescriptor = [&](const auto &input) {
    OraclePartitionDescriptor<std::string> result;
    if (input.name) result.name = name(*input.name);
    if (input.tablespace) result.tablespace = name(*input.tablespace);
    result.bounds = input.bounds;
    result.defaultPartition = input.defaultPartition;
    result.groupedValues = input.groupedValues;
    result.rangeUpperBound = input.rangeUpperBound;
    result.origin = input.origin;
    return result;
  };
  if (in.oraclePartition) {
    const auto &source = *in.oraclePartition;
    auto partition = std::make_shared<BasicOraclePartitionSpec<std::string>>();
    const auto names = [&](const auto &input) {
      std::vector<std::string> output;
      for (const auto &part : input) output.push_back(name(part));
      return output;
    };
    const auto key = [&](const auto &input) {
      return OraclePartitionKey<std::string>{input.method, names(input.columns), input.origin};
    };
    const auto quantity = [&](const auto &input) -> std::optional<OraclePartitionQuantity<std::string>> {
      if (!input) return {};
      return OraclePartitionQuantity<std::string>{input->count, names(input->tablespaces)};
    };
    partition->key = key(source.key);
    if (source.subpartitionKey) partition->subpartitionKey = key(*source.subpartitionKey);
    partition->interval = source.interval;
    partition->automaticList = source.automaticList;
    partition->subpartitionQuantityIsTemplate = source.subpartitionQuantityIsTemplate;
    partition->tablespaces = names(source.tablespaces);
    partition->quantity = quantity(source.quantity);
    partition->subpartitionQuantity = quantity(source.subpartitionQuantity);
    partition->rowMovement = source.rowMovement;
    partition->origin = source.origin;
    for (const auto &part : source.subpartitionTemplate) partition->subpartitionTemplate.push_back(lowerOraclePartitionDescriptor(part));
    for (const auto &input : source.partitions) {
      auto &part = partition->partitions.emplace_back();
      static_cast<OraclePartitionDescriptor<std::string> &>(part) = lowerOraclePartitionDescriptor(input);
      part.subpartitionQuantity = quantity(input.subpartitionQuantity);
      for (const auto &subpart : input.subpartitions) part.subpartitions.push_back(lowerOraclePartitionDescriptor(subpart));
    }
    visitOraclePartitionExpressions(*partition, [&](ExprId &expression) { expression = id(expression); });
    out.oraclePartition = std::move(partition);
  }
  if (in.oraclePartitionOperation) {
    const auto &source = *in.oraclePartitionOperation;
    auto operation = std::make_shared<BasicOraclePartitionOperation<std::string, std::vector<std::string>>>();
    operation->kind = source.kind;
    operation->storage = source.storage;
    operation->indexes = source.indexes;
    operation->splitKind = source.splitKind;
    operation->addMethod = source.addMethod;
    if (source.renamed) operation->renamed = name(*source.renamed);
    if (source.tablespace) operation->tablespace = name(*source.tablespace);
    operation->includeIndexes = source.includeIndexes;
    operation->validate = source.validate;
    operation->parallel = source.parallel;
    operation->exchangeTable = qualified(source.exchangeTable);
    operation->splitValues = source.splitValues;
    operation->subpartition = source.subpartition;
    operation->plural = source.plural;
    operation->mergeThrough = source.mergeThrough;
    operation->splitGroupedValues = source.splitGroupedValues;
    operation->cascade = source.cascade;
    operation->online = source.online;
    operation->origin = source.origin;
    for (const auto &input : source.targets) {
      auto &target = operation->targets.emplace_back();
      if (input.name) target.name = name(*input.name);
      target.keyValues = input.keyValues;
      target.origin = input.origin;
    }
    for (const auto &input : source.definitions)
      operation->definitions.push_back(lowerOraclePartitionDescriptor(input));
    visitOraclePartitionOperationExpressions(*operation, [&](ExprId &expression) { expression = id(expression); });
    out.oraclePartitionOperation = std::move(operation);
  }
  if (in.postgresPartition) {
    auto partition = std::make_shared<BasicPgPartitionSpec<std::string, std::vector<std::string>>>();
    partition->strategy = in.postgresPartition->strategy;
    partition->origin = in.postgresPartition->origin;
    for (const auto &key : in.postgresPartition->keys) {
      auto &lowered = partition->keys.emplace_back();
      if (key.column) lowered.column = name(*key.column);
      lowered.expression = id(key.expression);
      lowered.collation = qualified(key.collation);
      lowered.operatorClass = qualified(key.operatorClass);
      lowered.origin = key.origin;
    }
    out.postgresPartition = std::move(partition);
  }
  if (in.postgresPartitionLink) {
    auto link = std::make_shared<BasicPgPartitionLink<std::vector<std::string>>>();
    link->action = in.postgresPartitionLink->action;
    link->relation = qualified(in.postgresPartitionLink->relation);
    link->relationOrigin = in.postgresPartitionLink->relationOrigin;
    link->bounds = in.postgresPartitionLink->bounds;
    link->polarSkipConstraintValidation = in.postgresPartitionLink->polarSkipConstraintValidation;
    if (link->bounds) {
      for (auto &datum : link->bounds->lower) datum.expression = id(datum.expression);
      for (auto &datum : link->bounds->upper) datum.expression = id(datum.expression);
    }
    out.postgresPartitionLink = std::move(link);
  }
  out.postgresIndexOnly = in.postgresIndexOnly;
  out.postgresIndexDescendants = in.postgresIndexDescendants;
  if (in.oracleIndex) {
    const auto &source = *in.oracleIndex;
    auto index = std::make_shared<ModelOracleIndex>();
    index->operation = source.operation;
    index->bitmap = source.bitmap;
    index->subpartition = source.subpartition;
    index->origin = source.origin;
    if (source.partition) index->partition = name(*source.partition);
    if (source.rename) index->rename = name(*source.rename);
    for (const auto &option : source.options) {
      ModelOracleIndex::Option lowered{option.kind, {}, option.origin};
      std::visit([&](const auto &value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, NamePart>) lowered.value = name(value);
        else lowered.value = value;
      }, option.value);
      index->options.push_back(std::move(lowered));
    }
    out.oracleIndex = std::move(index);
  }
  if (in.oracleDomainIndex) {
    const auto &source = *in.oracleDomainIndex;
    auto index = std::make_shared<BasicOracleDomainIndex<std::string, std::vector<std::string>>>();
    index->type = qualified(source.type);
    index->parameters = source.parameters;
    index->parallelism = source.parallelism;
    index->degree = source.degree;
    index->local = source.local;
    index->online = source.online;
    index->unusable = source.unusable;
    index->origin = source.origin;
    for (const auto &partition : source.partitions)
      index->partitions.push_back({name(partition.name), partition.parameters, partition.origin});
    for (const auto column : source.filterColumns) index->filterColumns.push_back(id(column));
    for (const auto &order : source.orderColumns) index->orderColumns.push_back({id(order.column), order.descending});
    out.oracleDomainIndex = std::move(index);
  }
  out.mysqlSpecialIndex = lowerSpecialIndex(in.mysqlSpecialIndex);
  out.mysqlIndexVisibility = in.mysqlIndexVisibility;
  for (const auto &index : in.tableIndexes)
    out.tableIndexes.push_back(lowerTableIndex(index));
  for (const auto &source : in.sqlServerLocalIndexes) {
    auto &index = out.sqlServerLocalIndexes.emplace_back();
    index.name = name(source.name);
    index.clustering = source.clustering;
    index.unique = source.unique;
    index.explicitKeys = source.explicitKeys;
    index.hashBuckets = source.hashBuckets;
    index.inlineColumn = source.inlineColumn;
    index.origin = source.origin;
    index.nameOrigin = source.nameOrigin;
    for (const auto &key : source.keys) index.keys.push_back({name(key.name), key.descending, key.origin});
    for (const auto &column : source.included) index.included.push_back({name(column.name), {}, column.origin});
  }
  out.sqlServerMemoryOptimization = in.sqlServerMemoryOptimization;
  if (in.auroraDsqlSequence) out.auroraDsqlSequence = auroraSequence(*in.auroraDsqlSequence);
  for (const auto &opt : in.sequenceOptions)
    out.sequenceOptions.push_back({opt.first, id(opt.second)});
  if (in.mariaDbSequenceType)
    out.mariaDbSequenceType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(
        lowerTypeSpec(c, *in.mariaDbSequenceType));
  out.postgresSequenceType = in.postgresSequenceType;
  if (in.h2SequenceType)
    out.h2SequenceType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(
        lowerTypeSpec(c, *in.h2SequenceType));
  out.predicate = id(in.predicate);
  out.commentValue = id(in.commentValue);
  if (in.commentColumn) out.commentColumn = name(*in.commentColumn);
  for (const auto &signature : in.routineIdentities) {
    auto &output = out.routineIdentities.emplace_back();
    if (!signature) continue;
    output.emplace();
    for (const auto &argument : signature->arguments) {
      auto &lowered = output->arguments.emplace_back();
      lowered.mode = argument.mode;
      if (argument.name) lowered.name = name(*argument.name);
      lowered.type = lowerTypeSpec(c, argument.type);
    }
  }
  for (const auto &target : in.truncateTargets)
    out.truncateTargets.push_back(
        {qualified(target.name), target.only, target.descendants});
  out.ifExists = in.ifExists;
  out.ifNotExists = in.ifNotExists;
  out.orReplace = in.orReplace;
  out.temporary = in.temporary;
  out.globalTemporary = in.globalTemporary;
  out.unlogged = in.unlogged;
  out.unique = in.unique;
  out.globalIndex = in.globalIndex;
  out.withNoData = in.withNoData;
  out.timescaleContinuousAggregate = in.timescaleContinuousAggregate;
  out.purge = in.purge;
  out.truncateOnly = in.truncateOnly;
  out.truncateDescendants = in.truncateDescendants;
  out.restartIdentity = in.restartIdentity;
  out.reuseStorage = in.reuseStorage;
  out.dropBehavior = in.dropBehavior;
  out.engine = in.engine;
  out.characterSet = in.characterSet;
  out.collation = in.collation;
  out.tablespace = in.tablespace;
  out.damengAutoIncrementStart = in.damengAutoIncrementStart;
  out.onCommit = in.onCommit;
  out.viewCheck = in.viewCheck;
  out.spannerViewSecurity = in.spannerViewSecurity;
  out.postgresEnumLabels = in.postgresEnumLabels;
  if (in.postgresTypeAlter) {
    using Names = std::vector<std::string>;
    using Alter = BasicPgTypeAlter<std::string, Names>;
    auto mapped = std::visit([&](const auto &change) -> Alter {
      using Change = std::decay_t<decltype(change)>;
      if constexpr (std::is_same_v<Change, PgTypeRename<NamePart>>) {
        return PgTypeRename<std::string>{name(change.newName)};
      } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<NamePart>>) {
        return PgTypeSetSchema<std::string>{name(change.schema)};
      } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<NamePart>>) {
        BasicPgRoleReference<std::string> owner{change.kind, {}, change.origin};
        if (change.name) owner.name = name(*change.name);
        return owner;
      } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
        return change;
      } else {
        std::vector<BasicPgTypeAttributeAlter<std::string, Names>> attributes;
        attributes.reserve(change.size());
        for (const auto &attribute : change) {
          auto &mapped = attributes.emplace_back();
          mapped.action = attribute.action;
          mapped.attribute = name(attribute.attribute);
          if (attribute.newName) mapped.newName = name(*attribute.newName);
          if (attribute.type) mapped.type = lowerTypeSpec(c, *attribute.type);
          mapped.collation = qualified(attribute.collation);
          mapped.behavior = attribute.behavior;
          mapped.ifExists = attribute.ifExists;
          mapped.origin = attribute.origin;
          mapped.attributeOrigin = attribute.attributeOrigin;
        }
        return attributes;
      }
    }, *in.postgresTypeAlter);
    out.postgresTypeAlter = std::make_shared<Alter>(std::move(mapped));
  }
  if (const auto &source = in.postgresNamespace) {
    auto ns = std::make_shared<ModelPgNamespace>();
    ns->action = source->action;
    ns->inferredSchemaName = source->inferredSchemaName;
    if (source->owner) {
      ns->owner.emplace();
      ns->owner->kind = source->owner->kind;
      if (source->owner->name) ns->owner->name = name(*source->owner->name);
      ns->owner->origin = source->owner->origin;
    }
    if (source->newName) ns->newName = name(*source->newName);
    if (source->tablespace) ns->tablespace = name(*source->tablespace);
    ns->setting = source->setting;
    for (const auto &option : source->options) {
      ModelPgNamespace::Option mapped{option.kind, {}, option.origin};
      std::visit([&](const auto &value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, PgDatabaseNameValue<NamePart>>)
          mapped.value = PgDatabaseNameValue<std::string>{name(value.name)};
        else mapped.value = value;
      }, option.value);
      ns->options.push_back(std::move(mapped));
    }
    ns->origin = source->origin;
    out.postgresNamespace = std::move(ns);
  }
  if (const auto &source = in.oracleView) {
    auto view = std::make_shared<ModelOracleView>();
    view->action = source->action;
    view->force = source->force;
    view->editionable = source->editionable;
    view->editioning = source->editioning;
    view->bequeathCurrentUser = source->bequeathCurrentUser;
    view->restriction = source->restriction;
    if (source->constraint) view->constraint = name(*source->constraint);
    view->build = source->build;
    if (source->tablespace) view->tablespace = name(*source->tablespace);
    view->reducedPrecision = source->reducedPrecision;
    view->usingIndex = source->usingIndex;
    view->queryRewrite = source->queryRewrite;
    view->refreshClause = source->refreshClause;
    view->refresh = source->refresh;
    view->timing = source->timing;
    view->refreshIdentity = source->refreshIdentity;
    view->origin = source->origin;
    out.oracleView = std::move(view);
  }
  out.sqlServerCreateOrAlter = in.sqlServerCreateOrAlter;
  out.sqlServerViewAttributes = in.sqlServerViewAttributes;
  out.mysqlViewOptions = in.mysqlViewOptions;
  out.mysqlLoadableFunction = in.mysqlLoadableFunction;
  if (in.duckDbMacro) {
    auto macro = std::make_shared<BasicDuckDbMacro<std::string, std::vector<std::string>>>();
    macro->functionKeyword = in.duckDbMacro->functionKeyword;
    macro->table = in.duckDbMacro->table;
    for (const auto &parameter : in.duckDbMacro->parameters)
      macro->parameters.push_back({c.ast.identifier(parameter.name.identifier), parameter.origin,
          parameter.type ? std::optional{type(*parameter.type)} : std::nullopt, id(parameter.defaultValue)});
    out.name.clear();
    for (const auto &part : in.name) out.name.push_back(c.ast.identifier(part.identifier));
    if (!out.names.empty()) out.names = {out.name};
    out.duckDbMacro = std::move(macro);
  }
  out.mysqlStorageOptions = in.mysqlStorageOptions;
  out.tableComment = in.tableComment;
  out.tableCommentOrigin = in.tableCommentOrigin;
  out.mysqlNdbTable = in.mysqlNdbTable;
  if (in.mysqlNdbStorage) {
    const auto &storage = *in.mysqlNdbStorage;
    BasicMySqlNdbTableStorage<std::string> model;
    if (storage.tablespace) model.tablespace = name(*storage.tablespace);
    model.storage = storage.storage;
    model.tablespaceOrigin = storage.tablespaceOrigin;
    out.mysqlNdbStorage = std::make_shared<const BasicMySqlNdbTableStorage<std::string>>(std::move(model));
  }
  if (in.trino) {
    using TrinoDdl = BasicTrinoDdl<std::string, std::vector<std::string>>;
    auto native = std::make_shared<TrinoDdl>();
    native->viewSecurity = in.trino->viewSecurity;
    native->gracePeriod = id(in.trino->gracePeriod);
    native->whenStale = in.trino->whenStale;
    native->withData = in.trino->withData;
    if (in.trino->authorization) {
      const auto &authorization = *in.trino->authorization;
      native->authorization = TrinoDdl::Principal{authorization.kind, name(authorization.name)};
    }
    const auto properties = [&](const auto &source, auto &target) {
      for (const auto &entry : source)
        target.push_back({name(entry.name), id(entry.value), entry.origin});
    };
    properties(in.trino->properties, native->properties);
    for (const auto &entry : in.trino->columnProperties) {
      auto &column = native->columnProperties.emplace_back(entry.first, std::vector<BasicTrinoProperty<std::string>>{});
      properties(entry.second, column.second);
    }
    for (const auto &like : in.trino->likes)
      native->likes.push_back({qualified(like.table), like.beforeColumn, like.including, like.origin});
    out.trino = std::move(native);
  }
  out.tabletCount = in.tabletCount;
  out.yugabyteSplitOrigin = in.yugabyteSplitOrigin;
  out.yugabyteIndexNonconcurrently = in.yugabyteIndexNonconcurrently;
  out.yugabyteSplitPoints = in.yugabyteSplitPoints;
  for (auto &point : out.yugabyteSplitPoints)
    for (auto &bound : point.bounds) bound.expression = id(bound.expression);
  if (in.olap) {
    const auto &source = *in.olap;
    auto &layout = out.olap.emplace();
    layout.key = source.key;
    layout.distribution = source.distribution;
    layout.buckets = source.buckets;
    layout.automaticBuckets = source.automaticBuckets;
    layout.properties = source.properties;
    layout.keyOrigin = source.keyOrigin;
    layout.distributionOrigin = source.distributionOrigin;
    layout.sortOrigin = source.sortOrigin;
    for (auto column : source.keyColumns) layout.keyColumns.push_back(name(column));
    for (auto column : source.distributionColumns) layout.distributionColumns.push_back(name(column));
    for (auto column : source.sortColumns) layout.sortColumns.push_back(name(column));
  }
  if (in.redshiftLayout) {
    const auto &source = *in.redshiftLayout;
    auto layout = std::make_shared<BasicRedshiftLayout<std::string>>();
    layout->distribution = source.distribution;
    layout->sortStyle = source.sortStyle;
    if (source.distributionKey) layout->distributionKey = name(*source.distributionKey);
    for (const auto &key : source.sortKeys) layout->sortKeys.push_back(name(key));
    layout->backup = source.backup;
    layout->automaticEncoding = source.automaticEncoding;
    layout->origin = source.origin;
    out.redshiftLayout = std::move(layout);
  }
  const auto lowerInterleave = [&](const auto &source) -> std::optional<BasicSpannerInterleave<std::vector<std::string>>> {
    if (!source) return {};
    return BasicSpannerInterleave<std::vector<std::string>>{
        qualified(source->parent), source->enforceParent, source->onDelete, source->origin};
  };
  out.spannerInterleave = lowerInterleave(in.spannerInterleave);
  out.spannerIndexInterleave = lowerInterleave(in.spannerIndexInterleave);
  if (in.spannerTtl) {
    const auto &source = *in.spannerTtl;
    auto &ttl = out.spannerTtl.emplace();
    ttl.action = source.action;
    if (source.column) ttl.column = name(*source.column);
    ttl.interval = source.interval;
    ttl.origin = source.origin;
    ttl.intervalOrigin = source.intervalOrigin;
    ttl.columnOrigin = source.columnOrigin;
  }
  out.igniteIndex = in.igniteIndex;
  if (in.igniteZone) {
    const auto &source = *in.igniteZone;
    auto zone = std::make_shared<BasicIgniteZone<std::string>>();
    zone->options = source.options;
    zone->storageProfiles = source.storageProfiles;
    if (source.renameTo) zone->renameTo = name(*source.renameTo);
    zone->makeDefault = source.makeDefault;
    zone->legacySyntax = source.legacySyntax;
    zone->origin = source.origin;
    out.igniteZone = std::move(zone);
  }
  if (in.igniteTable) {
    const auto &source = *in.igniteTable;
    auto &table = out.igniteTable.emplace();
    table.cacheOptions = source.cacheOptions;
    for (const auto &key : source.colocation) table.colocation.push_back(name(key));
    table.colocationOrigins = source.colocationOrigins;
    if (source.zone) table.zone = name(*source.zone);
    table.storageProfile = source.storageProfile;
  }
  if (in.sharding) {
    const auto &source = *in.sharding;
    auto &layout = out.sharding.emplace();
    layout.placement = source.placement;
    if (source.key) layout.key = name(*source.key);
    if (source.group) layout.group = name(*source.group);
    layout.origin = source.origin;
    layout.keyOrigin = source.keyOrigin;
  }
  if (in.drdsLayout) out.drdsLayout = lowerDrds(*in.drdsLayout);
  if (in.singleStoreLayout) {
    const auto &source = *in.singleStoreLayout;
    auto layout = std::make_shared<BasicSingleStoreLayout<std::string>>();
    layout->rowstore = source.rowstore;
    layout->reference = source.reference;
    layout->prefix = source.prefix;
    const auto lowerKey = [&](const auto &key) {
      BasicSingleStoreKey<std::string> result;
      if (key.name) result.name = name(*key.name);
      result.columns = qualified(key.columns);
      result.columnOrigins = key.columnOrigins;
      result.descending = key.descending;
      result.method = key.method;
      result.metadataOnly = key.metadataOnly;
      result.origin = key.origin;
      return result;
    };
    if (source.shard) layout->shard = lowerKey(*source.shard);
    if (source.sort) layout->sort = lowerKey(*source.sort);
    if (source.columnGroupName) layout->columnGroupName = name(*source.columnGroupName);
    layout->columnGroup = source.columnGroup;
    layout->options = source.options;
    out.singleStoreLayout = std::move(layout);
  }
  out.hologresProperties = in.hologresProperties;
  if (in.fireboltTable) {
    const auto &source = *in.fireboltTable;
    auto &layout = out.fireboltTable.emplace();
    layout.kind = source.kind;
    layout.kindOrigin = source.kindOrigin;
    layout.primaryIndexAction = source.primaryIndexAction;
    layout.clone = source.clone;
    layout.primaryIndex = qualified(source.primaryIndex);
    layout.primaryOrigins = source.primaryOrigins;
    layout.primaryOrigin = source.primaryOrigin;
    layout.partitionOrigin = source.partitionOrigin;
    layout.optionsOrigin = source.optionsOrigin;
    for (const auto key : source.partitions) layout.partitions.push_back(id(key));
    layout.options = source.options;
    for (auto &option : layout.options) option.expression = id(option.expression);
  }
  if (in.synapseTable) {
    const auto &source = *in.synapseTable;
    auto &layout = out.synapseTable.emplace();
    layout.distribution = source.distribution;
    layout.storage = source.storage;
    layout.maxDop = source.maxDop;
    layout.maxDopOrigin = source.maxDopOrigin;
    layout.distributionKeys = qualified(source.distributionKeys);
    layout.distributionOrigins = source.distributionOrigins;
    for (const auto &key : source.indexKeys)
      layout.indexKeys.push_back({name(key.column), key.descending, key.origin});
    if (source.partition) {
      auto &partition = layout.partition.emplace();
      partition.column = name(source.partition->column);
      partition.right = source.partition->right;
      partition.columnOrigin = source.partition->columnOrigin;
      partition.origin = source.partition->origin;
      for (const auto bound : source.partition->boundaries) partition.boundaries.push_back(id(bound));
    }
    layout.origin = source.origin;
  }
  if (in.snowflakeClone) {
    const auto &source = *in.snowflakeClone;
    auto clone = std::make_shared<BasicSnowflakeClone<std::vector<std::string>>>();
    clone->source = qualified(source.source);
    clone->snapshot = source.snapshot;
    if (clone->snapshot) clone->snapshot->value = id(clone->snapshot->value);
    clone->ignoreRetention = source.ignoreRetention;
    clone->ignoreHybridTables = source.ignoreHybridTables;
    clone->includeInternalStages = source.includeInternalStages;
    clone->copyGrants = source.copyGrants;
    clone->copyTags = source.copyTags;
    clone->copyComments = source.copyComments;
    clone->origin = source.origin;
    out.snowflakeClone = std::move(clone);
  }
  if (in.snowflakeDynamicTable) {
    const auto &source = *in.snowflakeDynamicTable;
    auto table = std::make_shared<BasicSnowflakeDynamicTable<std::string>>();
    table->action = source.action;
    table->transient = source.transient;
    table->copySession = source.copySession;
    table->lag = source.lag;
    if (source.warehouse) table->warehouse = name(*source.warehouse);
    if (source.initializationWarehouse) table->initializationWarehouse = name(*source.initializationWarehouse);
    table->refresh = source.refresh;
    table->initialize = source.initialize;
    table->schedulerEnabled = source.schedulerEnabled;
    table->retentionDays = source.retentionDays;
    table->extensionDays = source.extensionDays;
    table->columnComments = source.columnComments;
    table->origin = source.origin;
    out.snowflakeDynamicTable = std::move(table);
  }
  if (in.fabricWarehouseTable) {
    const auto &source = *in.fabricWarehouseTable;
    auto table = std::make_shared<BasicFabricWarehouseTable<std::string>>();
    table->storage = source.storage;
    table->clusteringColumns = qualified(source.clusteringColumns);
    table->clusteringOrigins = source.clusteringOrigins;
    table->selectInto = source.selectInto;
    table->options = source.options;
    out.fabricWarehouseTable = std::move(table);
  }
  out.pinotTable = in.pinotTable;
  out.cubridSerial = in.cubridSerial;
  if (in.cubridSerialOwner) out.cubridSerialOwner = name(*in.cubridSerialOwner);
  out.sqlAnywhereTemporaryTable = in.sqlAnywhereTemporaryTable;
  out.sapIqRlvStore = in.sapIqRlvStore;
  out.sapIqIndex = in.sapIqIndex;
  out.auroraDsqlAsync = in.auroraDsqlAsync;
  out.ksqlSource = in.ksqlSource;
  out.netezzaTable = in.netezzaTable;
  if (in.timesTenTable) {
    const auto &source = *in.timesTenTable;
    auto &table = out.timesTenTable.emplace();
    table.hashColumns = qualified(source.hashColumns);
    table.hashPages = source.hashPages;
    table.distribution = source.distribution;
    table.distributionColumns = qualified(source.distributionColumns);
    if (source.foreignKey) table.foreignKey = name(*source.foreignKey);
    if (source.aging) {
      auto &aging = table.aging.emplace();
      if (source.aging->column) aging.column = name(*source.aging->column);
      aging.lifetime = source.aging->lifetime;
      aging.cycle = source.aging->cycle;
      aging.enabled = source.aging->enabled;
    }
    table.origin = source.origin;
  }
  if (in.voltDbTable) {
    const auto &source = *in.voltDbTable;
    auto &table = out.voltDbTable.emplace();
    table.stream = source.stream;
    table.dropTtl = source.dropTtl;
    table.origin = source.origin;
    if (source.partition) table.partition = name(*source.partition);
    table.partitionOrigin = source.partitionOrigin;
    if (source.route) {
      auto &route = table.route.emplace();
      route.migrate = source.route->migrate;
      route.topic = source.route->topic;
      route.target = c.ast.identifier(source.route->target.identifier);
      route.events = source.route->events;
      for (const auto &field : source.route->key) route.key.push_back(name(field));
      for (const auto &field : source.route->value) route.value.push_back(name(field));
      route.origin = source.route->origin;
    }
    if (source.ttl) {
      table.ttl = BasicVoltTtl<std::string>{name(source.ttl->column), source.ttl->value, source.ttl->unit,
                                          source.ttl->batchSize, source.ttl->maxFrequency, source.ttl->origin};
    }
  }
  if (in.yellowbrickLayout) {
    const auto &source = *in.yellowbrickLayout;
    auto layout = std::make_shared<BasicYellowbrickLayout<std::string>>();
    layout->placement = source.placement;
    if (source.distributionColumn) layout->distributionColumn = name(*source.distributionColumn);
    for (const auto &column : source.orderColumns) layout->orderColumns.push_back(name(column));
    layout->clustered = source.clustered;
    layout->withData = source.withData;
    layout->distributionOrigin = source.distributionOrigin;
    layout->orderOrigin = source.orderOrigin;
    layout->partitionOrigin = source.partitionOrigin;
    for (const auto &partition : source.partitions)
      layout->partitions.push_back({name(partition.column), partition.buckets, id(partition.start),
                                   id(partition.end), id(partition.step), partition.outside,
                                   partition.nulls, partition.origin});
    out.yellowbrickLayout = std::move(layout);
  }
  out.sapAseTableLock = in.sapAseTableLock;
  if (in.sapAseSelectInto) {
    const auto &source = *in.sapAseSelectInto;
    auto &selectInto = out.sapAseSelectInto.emplace();
    if (source.segment) selectInto.segment = name(*source.segment);
    selectInto.logging = source.logging;
    selectInto.origin = source.origin;
  }
  if (in.athenaPartitionChange) {
    const auto &source = *in.athenaPartitionChange;
    auto change = std::make_shared<BasicAthenaPartitionChange<std::string>>();
    change->action = source.action;
    change->guarded = source.guarded;
    change->origin = source.origin;
    for (const auto &entry : source.partitions) {
      auto &partition = change->partitions.emplace_back();
      partition.location = entry.location;
      partition.origin = entry.origin;
      partition.locationOrigin = entry.locationOrigin;
      for (const auto &key : entry.keys)
        partition.keys.push_back({name(key.column), id(key.value), key.origin});
    }
    out.athenaPartitionChange = std::move(change);
  }
  if (in.athenaTable) {
    const auto &source = *in.athenaTable;
    auto table = std::make_shared<BasicAthenaTable<std::string>>();
    table->external = source.external;
    table->dataColumns = source.dataColumns;
    for (const auto &partition : source.partitions)
      table->partitions.push_back({name(partition.column), partition.transform, partition.width, partition.origin});
    table->bucketColumns = qualified(source.bucketColumns);
    table->bucketCount = source.bucketCount;
    table->rowFormat = source.rowFormat;
    table->serde = source.serde;
    table->storageFormat = source.storageFormat;
    table->inputFormat = source.inputFormat;
    table->outputFormat = source.outputFormat;
    table->location = source.location;
    table->delimiters = source.delimiters;
    table->serdeProperties = source.serdeProperties;
    table->tableProperties = source.tableProperties;
    table->origin = source.origin;
    table->locationOrigin = source.locationOrigin;
    out.athenaTable = std::move(table);
  }
  if (in.drillTable)
    out.drillTable = BasicDrillTable<std::string>{qualified(in.drillTable->partitions), in.drillTable->partitionOrigins};
  if (in.crateTable) {
    const auto &source = *in.crateTable;
    auto &layout = out.crateTable.emplace();
    const auto path = [&](const BasicCrateColumnPath<NamePart> &column) {
      return BasicCrateColumnPath<std::string>{name(column.column), column.fields, column.origin};
    };
    for (const auto &partition : source.partitions) layout.partitions.push_back(path(partition));
    if (source.routing) layout.routing = path(*source.routing);
    layout.shards = source.shards;
    layout.clusterOrigin = source.clusterOrigin;
    layout.settingsOrigin = source.settingsOrigin;
    for (const auto &entry : source.fullTextIndexes) {
      auto &index = layout.fullTextIndexes.emplace_back();
      index.name = name(entry.name);
      for (const auto &column : entry.columns) index.columns.push_back(path(column));
      index.analyzer = entry.analyzer;
      index.nameOrigin = entry.nameOrigin;
      index.origin = entry.origin;
    }
    layout.settings = source.settings;
    for (auto &setting : layout.settings) setting.expression = id(setting.expression);
  }
  if (in.ydbTable) {
    const auto &source = *in.ydbTable;
    auto &layout = out.ydbTable.emplace();
    layout.storage = source.storage;
    layout.partitions = qualified(source.partitions);
    layout.partitionOrigins = source.partitionOrigins;
    layout.settingsOrigin = source.settingsOrigin;
    layout.settings = source.settings;
    for (auto &setting : layout.settings) setting.expression = id(setting.expression);
    layout.resetTtl = source.resetTtl;
    if (source.ttl) {
      auto &policy = layout.ttl.emplace();
      policy.column = name(source.ttl->column);
      policy.columnOrigin = source.ttl->columnOrigin;
      policy.unit = source.ttl->unit;
      policy.origin = source.ttl->origin;
      for (const auto &tier : source.ttl->tiers)
        policy.tiers.push_back({tier.duration, tier.microseconds, qualified(tier.externalSource), tier.origin});
    }
  }
  if (in.monetDbTable) {
    out.monetDbTable = in.monetDbTable;
    out.monetDbTable->key = id(in.monetDbTable->key);
  }
  out.monetDbIndex = in.monetDbIndex;
  out.monetDbTableAccess = in.monetDbTableAccess;
  if (in.monetDbLink) {
    const auto &source = *in.monetDbLink;
    auto &link = out.monetDbLink.emplace();
    link.action = source.action;
    link.relation = qualified(source.relation);
    link.bound = source.bound;
    link.lower = id(source.lower);
    link.upper = id(source.upper);
    for (auto value : source.values) link.values.push_back(id(value));
    link.withNullValues = source.withNullValues;
    link.cascade = source.cascade;
    link.restrict = source.restrict;
    link.origin = source.origin;
    link.relationOrigin = source.relationOrigin;
  }
  out.polarDbXPartitionPrefix = in.polarDbXPartitionPrefix;
  out.polarDbXDatabase = in.polarDbXDatabase;
  out.polarDbXIndex = lowerDistributedIndex(in.polarDbXIndex);
  if (in.yashanTable) {
    const auto &source = *in.yashanTable;
    auto &table = out.yashanTable.emplace();
    table.organization = source.organization;
    table.organizationOrigin = source.organizationOrigin;
    for (const auto &key : source.sortColumns) table.sortColumns.push_back(name(key));
    table.sortColumnOrigins = source.sortColumnOrigins;
    table.sortDescending = source.sortDescending;
    table.sortNullsFirst = source.sortNullsFirst;
    table.sortScol = source.sortScol;
    table.sortOrigin = source.sortOrigin;
    table.maintenance = source.maintenance;
  }
  out.kwDbTimeSeriesDatabase = in.kwDbTimeSeriesDatabase;
  if (in.kwDbTimeSeriesTable) {
    const auto &source = *in.kwDbTimeSeriesTable;
    auto &table = out.kwDbTimeSeriesTable.emplace();
    for (const auto &tag : source.tags) table.tags.push_back(column(tag));
    for (const auto &tag : source.primaryTags) table.primaryTags.push_back(name(tag));
    table.primaryTagOrigins = source.primaryTagOrigins;
    table.retention = source.retention;
    table.hashSize = source.hashSize;
    table.origin = source.origin;
  }
  if (in.transwarpLayout) {
    const auto &source = *in.transwarpLayout;
    auto &layout = out.transwarpLayout.emplace();
    layout.format = source.format;
    layout.location = source.location;
    layout.external = source.external;
    layout.bucketCount = source.bucketCount;
    for (const auto &key : source.bucketColumns) layout.bucketColumns.push_back(name(key));
    layout.bucketColumnOrigins = source.bucketColumnOrigins;
    for (const auto &order : source.order)
      layout.order.push_back({name(order.column), order.descending, order.origin});
    for (const auto &partition : source.partitionColumns) layout.partitionColumns.push_back(column(partition));
    layout.properties = source.properties;
    layout.rowKey = source.rowKey;
    layout.origin = source.origin;
  }
  if (in.transwarpSecondaryIndex) {
    const auto &source = *in.transwarpSecondaryIndex;
    out.transwarpSecondaryIndex = BasicTranswarpSecondaryIndex<std::string>{
        name(source.column), source.add, source.origin};
  }
  out.cqlKeyspace = in.cqlKeyspace;
  if (in.couchbaseNamespace) {
    const auto &native = *in.couchbaseNamespace;
    auto &command = out.couchbaseNamespace.emplace();
    command.object = native.object;
    command.guard = native.guard;
    if (native.nameSpace) command.nameSpace = name(*native.nameSpace);
    command.options = id(native.options);
    command.nameOrigin = native.nameOrigin;
    command.origin = native.origin;
  }
  if (in.couchbaseIndex) {
    const auto &native = *in.couchbaseIndex;
    auto &index = out.couchbaseIndex.emplace();
    index.action = native.action;
    index.engine = native.engine;
    index.guard = native.guard;
    index.primary = native.primary;
    index.legacyDropTarget = native.legacyDropTarget;
    if (native.nameSpace) index.nameSpace = name(*native.nameSpace);
    index.options = id(native.options);
    index.origin = native.origin;
    index.includeMissing = native.includeMissing;
    for (const auto key : native.hashPartitionKeys) index.hashPartitionKeys.push_back(id(key));
    for (const auto &entry : native.build)
      if (const auto *dynamic = std::get_if<ExprId>(&entry.value))
        index.build.push_back({id(*dynamic), entry.origin});
      else
        index.build.push_back({name(std::get<NamePart>(entry.value)), entry.origin});
  }
  if (in.cqlIndex) {
    const auto &source = *in.cqlIndex;
    auto &index = out.cqlIndex.emplace();
    index.className = source.className;
    index.implementation = source.implementation;
    index.custom = source.custom;
    index.optionsSpecified = source.optionsSpecified;
    index.options = source.options;
    index.origin = source.origin;
    index.localPartition = qualified(source.localPartition);
    for (const auto &entry : source.targets)
      index.targets.push_back({name(entry.column), entry.selector, entry.origin});
  }
  if (in.cqlLayout) {
    const auto &source = *in.cqlLayout;
    auto &layout = out.cqlLayout.emplace();
    layout.defaultTtl = source.defaultTtl;
    layout.origin = source.origin;
    for (const auto &entry : source.clusteringOrder)
      layout.clusteringOrder.push_back({name(entry.name), entry.descending, entry.origin});
  }
  if (in.flinkLayout) {
    const auto &source = *in.flinkLayout;
    auto &layout = out.flinkLayout.emplace();
    layout.options = source.options;
    layout.partitionOrigins = source.partitionOrigins;
    for (const auto &key : source.partitionColumns) layout.partitionColumns.push_back(name(key));
    if (source.watermark)
      layout.watermark = BasicFlinkLayout<std::string>::Watermark{name(source.watermark->column),
          id(source.watermark->expression), source.watermark->columnOrigin};
  }
  if (in.vastbaseLayout) {
    const auto &source = *in.vastbaseLayout;
    auto &layout = out.vastbaseLayout.emplace();
    layout.orientation = source.orientation;
    layout.compressed = source.compressed;
    layout.parameters = source.parameters;
    for (const auto &key : source.clusterKey) layout.clusterKey.push_back(name(key));
    layout.clusterKeyOrigins = source.clusterKeyOrigins;
    layout.clusterOrigin = source.clusterOrigin;
  }
  if (in.sunDbLayout) {
    const auto &source = *in.sunDbLayout;
    auto &layout = out.sunDbLayout.emplace();
    layout.placement = source.placement;
    layout.clusterWide = source.clusterWide;
    layout.count = source.count;
    layout.keyOrigins = source.keyOrigins;
    layout.groupOrigins = source.groupOrigins;
    layout.origin = source.origin;
    for (const auto &key : source.keys) layout.keys.push_back(name(key));
    for (const auto &group : source.groups) layout.groups.push_back(name(group));
    for (const auto &shard : source.shards) {
      auto &result = layout.shards.emplace_back();
      result.name = name(shard.name);
      if (shard.group) result.group = name(*shard.group);
      result.boundary = shard.boundary;
      result.origin = shard.origin;
      for (const auto value : shard.values) result.values.push_back(id(value));
    }
  }
  if (in.goldenDistribution) {
    const auto &source = *in.goldenDistribution;
    auto &distribution = out.goldenDistribution.emplace();
    distribution.range = source.range;
    distribution.keyOrigins = source.keyOrigins;
    for (const auto &key : source.keys) distribution.keys.push_back(name(key));
    distribution.origin = source.origin;
    for (const auto &shard : source.shards) {
      auto &result = distribution.shards.emplace_back();
      result.group = name(shard.group);
      result.maximum = shard.maximum;
      for (const auto value : shard.bound) result.bound.push_back(id(value));
      result.origin = shard.origin;
    }
  }
  out.manticoreTableOptions = in.manticoreTableOptions;
  if (in.xuguPartitions) {
    auto &layout = out.xuguPartitions.emplace();
    const auto lowerLevel = [&](const auto &source, auto &level) {
      level.method = source.method;
      level.keyOrigins = source.keyOrigins;
      for (const auto &key : source.keys) level.keys.push_back(name(key));
      for (const auto &entry : source.entries) {
        auto &result = level.entries.emplace_back();
        if (entry.name) result.name = name(*entry.name);
        result.boundary = entry.boundary;
        for (const auto value : entry.values) result.values.push_back(id(value));
        result.origin = entry.origin;
      }
      level.count = source.count;
      level.interval = source.interval;
      level.origin = source.origin;
    };
    lowerLevel(in.xuguPartitions->primary, layout.primary);
    if (in.xuguPartitions->secondary) lowerLevel(*in.xuguPartitions->secondary, layout.secondary.emplace());
  }
  out.gbase8cStorage = in.gbase8cStorage;
  if (in.mppStorage) {
    const auto &parsed = *in.mppStorage;
    auto &storage = out.mppStorage.emplace();
    storage.accessMethod = qualified(parsed.accessMethod);
    storage.orientation = parsed.orientation;
    storage.appendOptimized = parsed.appendOptimized;
    storage.checksum = parsed.checksum;
    storage.encoding = parsed.encoding;
    storage.origin = parsed.origin;
    lowerIndexOptions(parsed.relOptions, storage.relOptions);
    for (const auto &column : parsed.columnEncodings)
      storage.columnEncodings.push_back({name(column.column), column.encoding});
  }
  if (in.iotDbTree) {
    auto &tree = out.iotDbTree.emplace();
    tree.aligned = in.iotDbTree->aligned;
    for (const auto &source : in.iotDbTree->measurements) {
      auto &measurement = tree.measurements.emplace_back();
      measurement.name = name(source.name);
      if (source.alias) measurement.alias = name(*source.alias);
      measurement.type = source.type;
      measurement.encoding = source.encoding;
      measurement.compressor = source.compressor;
      measurement.tags = source.tags;
      measurement.attributes = source.attributes;
      measurement.origin = source.origin;
    }
  }
  if (in.gbase8sLayout) {
    const auto &source = *in.gbase8sLayout;
    auto &layout = out.gbase8sLayout.emplace();
    layout.tableKind = source.tableKind;
    layout.logging = source.logging;
    layout.nlsCaseInsensitive = source.nlsCaseInsensitive;
    if (source.dbspace) layout.dbspace = name(*source.dbspace);
    layout.lockMode = source.lockMode;
    if (source.fragmentation) {
      auto &fragments = layout.fragmentation.emplace();
      fragments.roundRobin = source.fragmentation->roundRobin;
      fragments.origin = source.fragmentation->origin;
      for (const auto &entry : source.fragmentation->entries) {
        std::optional<std::string> fragment;
        if (entry.name) fragment = name(*entry.name);
        fragments.entries.push_back({std::move(fragment), name(entry.dbspace), id(entry.predicate),
                                     entry.remainder, entry.origin});
      }
    }
  }
  out.hsqlTableStorage = in.hsqlTableStorage;
  out.derbyTemporaryTable = in.derbyTemporaryTable;
  if (out.derbyTemporaryTable && out.name.size() == 1)
    out.name.insert(out.name.begin(), "SESSION");
  out.informixNoLog = in.informixNoLog;
  out.teradataMultiset = in.teradataMultiset;
  out.teradataCtas = in.teradataCtas;
  if (in.mppLayout) {
    const auto &source = *in.mppLayout;
    auto &layout = out.mppLayout.emplace();
    for (const auto &column : source.distributionColumns) layout.distributionColumns.push_back(name(column));
    for (const auto &column : source.partitionColumns) layout.partitionColumns.push_back(name(column));
    for (const auto &column : source.sortColumns) layout.sortColumns.push_back(name(column));
    layout.segmentation = id(source.segmentation);
    layout.replicated = source.replicated;
    layout.primaryIndex = source.primaryIndex;
    layout.placement = source.placement;
    if (source.targetGroup) layout.targetGroup = name(*source.targetGroup);
    for (const auto &target : source.targetNodes) layout.targetNodes.push_back(name(target));
    for (const auto &operatorClass : source.distributionOperatorClasses)
      layout.distributionOperatorClasses.push_back(qualified(operatorClass));
    if (source.primaryIndexName) layout.primaryIndexName = name(*source.primaryIndexName);
    layout.origin = source.origin;
  }
  if (in.risingWaveWatermark) {
    const auto &source = *in.risingWaveWatermark;
    out.risingWaveWatermark = BasicRisingWaveWatermark<std::string>{
        name(source.column), id(source.expression), source.withTtl, source.columnOrigin, source.origin};
  }
  out.risingWaveEmit = in.risingWaveEmit;
  out.risingWaveAppendOnly = in.risingWaveAppendOnly;
  if (in.materializeView) {
    const auto &source = *in.materializeView;
    auto &view = out.materializeView.emplace();
    if (source.cluster) view.cluster = name(*source.cluster);
    const auto lowerColumns = [&](const auto &columns, auto &target) {
      for (const auto &column : columns) target.push_back({name(column.name), column.origin});
    };
    lowerColumns(source.assertNotNull, view.assertNotNull);
    lowerColumns(source.partitionBy, view.partitionBy);
  }
  out.hanaStorage = in.hanaStorage;
  if (in.phoenixLayout) {
    out.phoenixLayout = in.phoenixLayout;
    for (auto &point : out.phoenixLayout->splitPoints) point = id(point);
  }
  if (in.lakehouseLayout) {
    const auto &source = *in.lakehouseLayout;
    auto &layout = out.lakehouseLayout.emplace();
    for (const auto &key : source.partitions)
      layout.partitions.push_back({name(key.column), key.transform, key.size, key.origin});
    for (const auto &key : source.localSort) layout.localSort.push_back(name(key));
    for (const auto key : source.clustering) layout.clustering.push_back(id(key));
    for (const auto key : source.partitionExpressions) layout.partitionExpressions.push_back(id(key));
    layout.clusteringMethod = source.clusteringMethod;
    layout.fileFormat = source.fileFormat;
    layout.location = source.location;
    layout.origin = source.origin;
  }
  out.distribution = in.distribution;
  for (const auto &member : in.oceanBaseTableGroupMembers)
    out.oceanBaseTableGroupMembers.push_back({qualified(member.table), member.origin});
  if (in.tiDbTtl) {
    const auto &source = *in.tiDbTtl;
    auto ttl = std::make_shared<BasicTiDbTtl<std::string>>();
    if (source.rule)
      ttl->rule.emplace(BasicTiDbTtl<std::string>::Rule{
          name(source.rule->column), source.rule->columnOrigin, id(source.rule->amount), source.rule->unit});
    ttl->enabled = source.enabled;
    ttl->jobInterval = id(source.jobInterval);
    ttl->remove = source.remove;
    ttl->origin = source.origin;
    out.tiDbTtl = std::move(ttl);
  }
  out.indexScope = in.indexScope;
  if (in.partitionOperation) {
    const auto &source = *in.partitionOperation;
    auto &operation = out.partitionOperation.emplace();
    operation.kind = source.kind;
    operation.all = source.all;
    operation.count = source.count;
    operation.partitionMethod = source.partitionMethod;
    lowerPartitions(source.definitions, operation.definitions);
    operation.targets = qualified(source.targets);
    operation.exchangeTable = qualified(source.exchangeTable);
    operation.validation = source.validation;
    operation.origin = source.origin;
  }
  if (in.partition) out.partition = lowerPartition(*in.partition);
  return out;
}
} // namespace quesail::sql::compiler
