#include "sqlserver_alter_index.hpp"
#include "mysql_online_ddl.hpp"
#include "postgres_namespace.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <iomanip>
#include <ostream>
namespace quesail::sql::compiler {
namespace {
class DdlJson {
  std::ostream &out;
  const Compilation &c;

public:
  DdlJson(std::ostream &stream, const Compilation &compilation)
      : out(stream), c(compilation) {}
  template<class Name>
  void mysqlSpecialIndex(const BasicMySqlSpecialIndex<Name> &index) {
    key("mysqlSpecialIndex");
    out << "{\"kind\":";
    value(std::string(index.kind == MySqlIndexKind::FullText ? "FULLTEXT" : "SPATIAL"));
    if (index.parser) {
      key("parser");
      value(*index.parser);
    }
    key("origin");
    range(index.origin);
    out << '}';
  }
  void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) {
    key("indexVisibility");
    out << "{\"visible\":";
    value(visibility.visible);
    key("origin");
    range(visibility.origin);
    out << '}';
  }
  template<class Name> void tableIndex(const BasicTableIndex<Name> &index) {
    out << "{\"name\":";
    if (index.name) value(*index.name);
    else out << "null";
    key("unique");
    value(index.unique);
    if (index.global) {
      key("global");
      value(true);
    }
    key("method");
    out << int(index.method);
    if (index.mysqlSpecialIndex) mysqlSpecialIndex(*index.mysqlSpecialIndex);
    if (index.polarDbX) polarDbXIndex(*index.polarDbX);
    if (index.ydb) {
      key("ydbIndex");
      out << "{\"asynchronous\":";
      value(index.ydb->asynchronous);
      key("keyColumns");
      list(index.ydb->keyColumns);
      key("coveredColumns");
      list(index.ydb->coveredColumns);
      out << '}';
    }
    if (index.visibility) mysqlIndexVisibility(*index.visibility);
    if (index.predicate) {
      key("predicate");
      out << index.predicate;
    }
    if (index.comment) {
      key("comment");
      value(*index.comment);
    }
    key("origin");
    range(index.origin);
    key("keys");
    out << '[';
    for (std::size_t i=0;i<index.keys.size();++i) {
      if (i) out << ',';
      const auto &part=index.keys[i];
      out << "{\"expression\":" << part.expression << ",\"prefixLength\":" << part.prefixLength;
      key("descending");
      value(part.descending);
      if (part.mysqlExpressionKey) {
        key("mysqlExpressionKey");
        value(true);
      }
      if (part.mysqlNdbIgnoredPrefix) {
        key("mysqlNdbIgnoredPrefix");
        out << part.mysqlNdbIgnoredPrefix;
      }
      out << '}';
    }
    out << "]}";
  }
  void value(const std::string &text) {
    out << '"';
    for (unsigned char ch : text) {
      if (ch == '"' || ch == '\\')
        out << '\\' << char(ch);
      else if (ch < 32)
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(ch)
            << std::dec;
      else
        out << char(ch);
    }
    out << '"';
  }
  void value(const NamePart &p) {
    out << "{\"text\":";
    value(c.ast.identifier(p.identifier));
    out << ",\"quoted\":" << (p.quoted ? "true" : "false") << '}';
  }
  void value(bool b) { out << (b ? "true" : "false"); }
  void value(const Db2iPhysicalName &name) {
    out << "{\"name\":";
    value(name.name);
    if (name.delimited) { key("delimited"); value(true); }
    key("origin");
    range(name.origin);
    out << '}';
  }
  template <class T> void value(const std::optional<T> &opt) {
    if (opt)
      value(*opt);
    else
      out << "null";
  }
  template <class Name> void value(const BasicCrateColumnPath<Name> &path) {
    out << "{\"column\":";
    value(path.column);
    key("fields"); list(path.fields);
    key("range"); range(path.origin);
    out << '}';
  }
  template <class Name> void value(const BasicCrateFullText<Name> &index) {
    out << "{\"name\":";
    value(index.name);
    key("columns"); list(index.columns);
    if (index.analyzer) { key("analyzer"); value(*index.analyzer); }
    key("range"); range(index.origin);
    out << '}';
  }
  void value(const CrateTableSetting &setting) {
    out << "{\"name\":";
    value(setting.name);
    if (setting.expression) { key("expression"); out << setting.expression; }
    if (setting.reset) { key("reset"); value(true); }
    key("range"); range(setting.origin);
    out << '}';
  }
  void value(const HologresPropertyColumn &column) {
    constexpr const char *modes[]{"default", "asc", "desc", "on", "off", "auto"};
    out << "{\"name\":";
    value(column.name);
    key("mode"); value(std::string(modes[static_cast<std::size_t>(column.mode)]));
    out << '}';
  }
  void value(const HologresProperty &property) {
    out << "{\"name\":";
    value(property.name);
    key("value"); value(property.value);
    key("range"); range(property.origin);
    key("valueRange"); range(property.valueOrigin);
    if (property.ttlSeconds) {
      key("ttlSeconds"); out << *property.ttlSeconds;
    }
    if (property.orientation) {
      constexpr const char *orientations[]{"row", "column", "row,column"};
      key("orientation"); value(std::string(orientations[static_cast<std::size_t>(*property.orientation)]));
    }
    if (!property.columns.empty()) {
      key("columns"); list(property.columns);
    }
    out << '}';
  }
  template <class T> void list(const std::vector<T> &values) {
    out << '[';
    bool comma = false;
    for (const auto &v : values) {
      if (comma)
        out << ',';
      comma = true;
      value(v);
    }
    out << ']';
  }
  void key(const char *name) {
    out << ',';
    value(std::string(name));
    out << ':';
  }
  template<class Name>
  void oraclePartitionQuantity(const OraclePartitionQuantity<Name> &quantity) {
    out << "{\"count\":" << quantity.count;
    key("tablespaces");
    list(quantity.tablespaces);
    out << '}';
  }
  template<class Name>
  void oraclePartitionDescriptor(const OraclePartitionDescriptor<Name> &part) {
    out << "{\"name\":";
    value(part.name);
    key("tablespace"); value(part.tablespace);
    key("default"); value(part.defaultPartition);
    key("range"); range(part.origin);
    key("bounds");
    oraclePartitionBounds(part.bounds);
    key("groupedValues"); value(part.groupedValues);
    key("rangeUpperBound"); value(part.rangeUpperBound);
  }
  void oraclePartitionTuple(const std::vector<OraclePartitionBound> &tuple) {
    out << '[';
    for (std::size_t i = 0; i < tuple.size(); ++i) {
      if (i) out << ',';
      const auto &bound = tuple[i];
      out << "{\"expression\":" << bound.expression;
      key("maximum"); value(bound.maximum);
      key("range"); range(bound.origin);
      out << '}';
    }
    out << ']';
  }
  void oraclePartitionBounds(const std::vector<std::vector<OraclePartitionBound>> &bounds) {
    out << '[';
    for (std::size_t i = 0; i < bounds.size(); ++i) {
      if (i) out << ',';
      oraclePartitionTuple(bounds[i]);
    }
    out << ']';
  }
  template<class Name, class Qualified>
  void oraclePartitionOperation(const BasicOraclePartitionOperation<Name, Qualified> &operation) {
    key("oraclePartitionOperation");
    out << "{\"kind\":";
    value(std::string(oraclePartitionOperationName(operation.kind)));
    key("range"); range(operation.origin);
    key("subpartition"); value(operation.subpartition);
    key("plural"); value(operation.plural);
    key("storage"); out << int(operation.storage);
    key("indexes"); out << int(operation.indexes);
    key("splitKind"); out << int(operation.splitKind);
    if (operation.addMethod) {
      key("addMethod"); value(std::string(oraclePartitionMethodName(*operation.addMethod)));
    }
    key("renamed"); value(operation.renamed);
    key("tablespace"); value(operation.tablespace);
    key("includeIndexes"); value(operation.includeIndexes);
    key("validate"); value(operation.validate);
    if (operation.parallel) {
      key("parallel"); out << *operation.parallel;
    }
    key("exchangeTable"); list(operation.exchangeTable);
    key("mergeThrough"); value(operation.mergeThrough);
    key("splitGroupedValues"); value(operation.splitGroupedValues);
    key("online"); value(operation.online);
    key("cascade"); value(operation.cascade);
    key("splitValues"); oraclePartitionBounds(operation.splitValues);
    key("targets");
    out << '[';
    for (std::size_t i = 0; i < operation.targets.size(); ++i) {
      if (i) out << ',';
      const auto &target = operation.targets[i];
      out << "{\"name\":";
      value(target.name);
      key("range"); range(target.origin);
      key("keyValues"); oraclePartitionTuple(target.keyValues);
      out << '}';
    }
    out << ']';
    key("definitions");
    out << '[';
    for (std::size_t i = 0; i < operation.definitions.size(); ++i) {
      if (i) out << ',';
      oraclePartitionDescriptor(operation.definitions[i]);
      out << '}';
    }
    out << "]}";
  }
  template<class Name>
  void oraclePartition(const BasicOraclePartitionSpec<Name> &partition) {
    const auto partitionKey = [&](const auto &layout) {
      out << "{\"method\":";
      value(std::string(oraclePartitionMethodName(layout.method)));
      key("columns"); list(layout.columns);
      key("range"); range(layout.origin);
      out << '}';
    };
    const auto children = [&](const auto &descriptors) {
      out << '[';
      for (std::size_t i = 0; i < descriptors.size(); ++i) {
        if (i) out << ',';
        oraclePartitionDescriptor(descriptors[i]);
        out << '}';
      }
      out << ']';
    };
    key("oraclePartition");
    out << "{\"key\":";
    partitionKey(partition.key);
    key("range"); range(partition.origin);
    key("interval"); out << partition.interval;
    key("automaticList"); value(partition.automaticList);
    key("tablespaces"); list(partition.tablespaces);
    key("rowMovement"); value(partition.rowMovement);
    if (partition.quantity) {
      key("quantity"); oraclePartitionQuantity(*partition.quantity);
    }
    if (partition.subpartitionKey) {
      key("subpartitionKey"); partitionKey(*partition.subpartitionKey);
      if (partition.subpartitionQuantity) {
        key("subpartitionQuantity"); oraclePartitionQuantity(*partition.subpartitionQuantity);
        key("subpartitionQuantityIsTemplate"); value(partition.subpartitionQuantityIsTemplate);
      }
      if (!partition.subpartitionTemplate.empty()) {
        key("subpartitionTemplate"); children(partition.subpartitionTemplate);
      }
    }
    key("partitions");
    out << '[';
    for (std::size_t i = 0; i < partition.partitions.size(); ++i) {
      if (i) out << ',';
      const auto &part = partition.partitions[i];
      oraclePartitionDescriptor(part);
      if (part.subpartitionQuantity) {
        key("subpartitionQuantity"); oraclePartitionQuantity(*part.subpartitionQuantity);
      }
      if (!part.subpartitions.empty()) {
        key("subpartitions"); children(part.subpartitions);
      }
      out << '}';
    }
    out << "]}";
  }
  template<class Name>
  void partitionDefinitions(const std::vector<PartitionDefinition<Name>> &definitions) {
    out << '[';
    for (std::size_t i = 0; i < definitions.size(); ++i) {
      if (i) out << ',';
      const auto &definition = definitions[i];
      out << "{\"name\":";
      value(definition.name);
      key("engine"); value(definition.engine);
      key("comment"); value(definition.comment);
      key("origin"); range(definition.origin);
      key("values"); out << '[';
      for (std::size_t n = 0; n < definition.values.size(); ++n) {
        if (n) out << ',';
        out << '[';
        for (std::size_t j = 0; j < definition.values[n].size(); ++j) {
          if (j) out << ',';
          const auto &bound = definition.values[n][j];
          out << "{\"expression\":" << bound.expression;
          key("maximum"); value(bound.maximum);
          key("origin"); range(bound.origin); out << '}';
        }
        out << ']';
      }
      out << ']';
      if (!definition.subpartitions.empty()) {
        key("subpartitions"); out << '[';
        bool comma = false;
        for (const auto &sub : definition.subpartitions) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":"; value(sub.name);
          key("engine"); value(sub.engine);
          key("comment"); value(sub.comment);
          key("origin"); range(sub.origin);
          out << '}';
        }
        out << ']';
      }
      out << '}';
    }
    out << ']';
  }

  template<class Name>
  void mysqlPartition(const BasicTablePartition<Name> &partition) {
    out << "{\"method\":";
    value(std::string(partition.method == PartitionMethod::Hash ? "hash" : partition.method == PartitionMethod::Key ? "key" :
                      partition.method == PartitionMethod::Range ? "range" : "list"));
    key("linear");
    value(partition.linear);
    key("columnList");
    value(partition.columnList);
    key("keyExpression");
    out << partition.keyExpression;
    key("columns");
    list(partition.columns);
    key("count");
    if (partition.count) out << *partition.count; else out << "null";
    key("algorithm");
    if (partition.algorithm) out << *partition.algorithm; else out << "null";
    if (partition.subpartition) {
      const auto &sub = *partition.subpartition;
      key("subpartition");
      out << "{\"method\":";
      value(std::string(sub.method == PartitionMethod::Key ? "key" : "hash"));
      key("linear"); value(sub.linear);
      key("keyExpression"); out << sub.keyExpression;
      key("columns"); list(sub.columns);
      key("count");
      if (sub.count) out << *sub.count; else out << "null";
      key("algorithm");
      if (sub.algorithm) out << *sub.algorithm; else out << "null";
      key("origin"); range(sub.origin);
      out << '}';
    }
    key("definitions"); partitionDefinitions(partition.definitions);
    out << '}';
  }
  template<class Name>
  void drdsLayout(const BasicDrdsLayout<Name> &layout) {
    out << "{\"locality\":";
    value(layout.locality);
    const auto rule = [&](const char *label, const auto &rule) {
      if (!rule) return;
      key(label);
      out << "{\"algorithm\":";
      value(rule->algorithm);
      key("columns");
      list(rule->columns);
      if (rule->argument) {
        key("argument");
        out << *rule->argument;
      }
      key("range");
      range(rule->origin);
      out << '}';
    };
    rule("database", layout.database);
    rule("table", layout.table);
    if (layout.tablePartitions) {
      key("tablePartitions");
      out << *layout.tablePartitions;
    }
    out << '}';
  }

  template<class Name>
  void polarDbXIndex(const BasicPolarDbXIndex<Name> &index) {
    key("polarDbXIndex");
    out << "{\"kind\":";
    constexpr const char *kinds[]{"local", "global", "clustered"};
    value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
    key("coveringColumns"); list(index.coveringColumns);
    if (index.partition) {
      key("partition");
      mysqlPartition(*index.partition);
    }
    if (index.drds) {
      key("drdsLayout");
      drdsLayout(*index.drds);
    }
    key("origin"); range(index.origin);
    out << '}';
  }

  void range(SourceRange origin) {
    out << '[' << origin.begin << ',' << origin.end << ']';
  }
  template <class Q> void type(const BasicTypeSpec<Q> &t) {
    out << "{\"name\":";
    list(t.name);
    key("nameQuoted");list(t.nameQuoted);
    key("arguments");
    out << '[';
    bool comma = false;
    for (const auto &a : t.arguments) {
      if (comma)
        out << ',';
      comma = true;
      out << "{\"kind\":" << int(a.kind) << ",\"value\":";
      value(a.value);
      out << '}';
    }
    out << ']';
    key("modifiers");
    list(t.modifiers);
    key("lengthSemantics");
    value(t.lengthSemantics);
    key("arrayDimensions");
    out << t.arrayDimensions;
    if (t.firebirdLegacyFloatPrecision) {
      key("firebirdLegacyFloatPrecision");
      value(true);
    }
    if (t.structured) {
      key("structured");
      out << "{\"kind\":";
      value(std::string(structuredTypeKindName(t.structured->kind)));
      key("names");
      out << '[';
      for (std::size_t i = 0; i < t.structured->names.size(); ++i) {
        if (i) out << ',';
        list(t.structured->names[i]);
      }
      out << ']';
      key("fields");
      out << '[';
      for (std::size_t i = 0; i < t.structured->fields.size(); ++i) {
        if (i) out << ',';
        type(t.structured->fields[i]);
      }
      out << "]}";
    }
    if (!t.firebirdArrayBounds.empty()) {
      key("firebirdArrayBounds");
      out << '[';
      for (std::size_t i = 0; i < t.firebirdArrayBounds.size(); ++i) {
        if (i) out << ',';
        const auto &bounds = t.firebirdArrayBounds[i];
        out << '[' << bounds.first << ',' << bounds.second << ']';
      }
      out << ']';
    }
    if (!t.h2ArrayCardinalities.empty()) {
      key("h2ArrayCardinalities");
      out << '[';
      for (std::size_t i = 0; i < t.h2ArrayCardinalities.size(); ++i) {
        if (i) out << ',';
        if (t.h2ArrayCardinalities[i]) out << *t.h2ArrayCardinalities[i];
        else out << "null";
      }
      out << ']';
    }
    if (t.anchor != TypeAnchor::None) {
      key("typeAnchor");
      value(std::string(t.anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE"));
    }
    if (t.sqlServerXml) {
      const auto &xml = *t.sqlServerXml;
      key("sqlServerXml"); out << "{\"mode\":";
      value(std::string(xml.mode == SqlServerXmlMode::Document ? "DOCUMENT" :
                        xml.mode == SqlServerXmlMode::Content ? "CONTENT" : "DEFAULT"));
      key("collection"); list(xml.collection); out << '}';
    }
    if(t.intervalType) {
      const auto &s=*t.intervalType;key("intervalType");out<<"{\"leading\":";value(std::string(intervalFieldName(s.leading)));
      key("trailing");value(std::string(intervalFieldName(s.trailing)));
      key("leadingPrecision");if(s.leadingPrecision)out<<*s.leadingPrecision;else out<<"null";
      key("fractionalPrecision");if(s.fractionalPrecision)out<<*s.fractionalPrecision;else out<<"null";
      key("prefixPrecision");value(s.prefixPrecision);out<<'}';
    }
    key("origin");
    range(t.origin);
    out << '}';
  }
  template <class N, class Q> void constraint(const BasicConstraint<N, Q> &k) {
    out << "{\"kind\":" << int(k.kind);
    key("name");
    value(k.name);
    key("columns");
    list(k.columns);
    key("referencedTable");
    list(k.referencedTable);
    key("referencedColumns");
    list(k.referencedColumns);
    key("check");
    out << k.check;
    key("onDelete");
    out << int(k.onDelete);
    key("onUpdate");
    out << int(k.onUpdate);
    key("deferrable");
    value(k.deferrable);
    key("initiallyDeferred");
    value(k.initiallyDeferred);
    if (k.cqlPartitionCount) {
      key("cqlPartitionCount");
      out << *k.cqlPartitionCount;
    }
    if (k.voltAssumeUnique) { key("voltAssumeUnique"); value(true); }
    if (k.auroraDsql) {
      const auto &spec = *k.auroraDsql;
      if (spec.notValid) { key("notValid"); range(*spec.notValid); }
      if (spec.usingIndex) { key("usingIndex"); value(*spec.usingIndex); }
      if (!spec.deleteActionColumns.empty()) {
        key("deleteActionColumns"); list(spec.deleteActionColumns);
      }
    }
    if (k.notEnforced) {
      key("notEnforced");
      value(true);
    }
    if (k.postgres) {
      const auto &options = *k.postgres;
      if (options.withoutOverlaps) { key("withoutOverlaps"); range(*options.withoutOverlaps); }
      if (options.period) { key("period"); range(*options.period); }
      if (options.referencedPeriod) { key("referencedPeriod"); range(*options.referencedPeriod); }
      if (options.nullsNotDistinct) { key("nullsNotDistinct"); value(options.nullsNotDistinct); }
      if (!options.includedColumns.empty()) { key("includedColumns"); list(options.includedColumns); }
      if (options.match != PgForeignKeyMatch::Default) {
        key("match");
        value(std::string(options.match == PgForeignKeyMatch::Full ? "FULL" : "SIMPLE"));
      }
    }
    if (k.clustering != PrimaryKeyClustering::Unspecified) {
      key("clustering");
      value(std::string(k.clustering == PrimaryKeyClustering::Clustered ? "clustered" : "nonclustered"));
    }
    if (!k.sqlServerKeyDescending.empty()) {
      key("sqlServerKeyDescending");
      list(k.sqlServerKeyDescending);
    }
    if (k.sqlServerHashBuckets) {
      key("sqlServerHashBuckets"); out << k.sqlServerHashBuckets->count;
    }
    if (k.sqlServerIgnoreDuplicateKeys) { key("sqlServerIgnoreDuplicateKeys"); value(*k.sqlServerIgnoreDuplicateKeys); }
    if (!k.spannerKeyDescending.empty()) {
      key("spannerKeyDescending");
      list(k.spannerKeyDescending);
    }
    if (k.ignitePrimaryKey) {
      const auto &index = *k.ignitePrimaryKey;
      key("ignitePrimaryKey");
      out << "{\"method\":";
      value(std::string(index.method == IgnitePrimaryIndex::Sorted ? "SORTED" : "HASH"));
      key("descending");
      list(index.descending);
      key("range");
      range(index.origin);
      out << '}';
    }
    if (!k.yugabyteKeyOrder.empty()) {
      key("yugabyteKeyOrder");
      out << '[';
      bool comma = false;
      for (const auto &part : k.yugabyteKeyOrder) {
        if (comma) out << ',';
        comma = true;
        using Order = YugabyteIndexOrder;
        out << "{\"order\":";
        value(std::string(part.order == Order::Hash ? "HASH" : part.order == Order::Ascending ? "ASC" :
                          part.order == Order::Descending ? "DESC" : "implicit"));
        if (part.hashGroupSize) {
          key("hashGroupSize");
          out << part.hashGroupSize;
        }
        if (!part.nulls.empty()) {
          key("nulls");
          value(part.nulls);
        }
        key("origin");
        range(part.origin);
        out << '}';
      }
      out << ']';
    }
    key("origin");
    range(k.origin);
    out << '}';
  }
  void postgresForeignOptions(const std::vector<PgForeignOption> &options) {
    if (options.empty()) return;
    key("options");
    out << '[';
    for (std::size_t i = 0; i < options.size(); ++i) {
      if (i) out << ',';
      const auto &option = options[i];
      out << "{\"action\":" << int(option.action);
      key("name");
      value(option.name);
      if (option.value) out << ",\"value\":\"[redacted]\"";
      out << '}';
    }
    out << ']';
  }
  void mppEncoding(const MppColumnEncoding &encoding) {
    out << "{\"range\":";
    range(encoding.origin);
    if (encoding.compression) {
      constexpr const char *methods[]{"none", "zlib", "zstd", "rle_type"};
      key("compression");
      value(std::string(methods[static_cast<std::size_t>(*encoding.compression)]));
    }
    if (encoding.compressionLevel) { key("compressionLevel"); out << *encoding.compressionLevel; }
    if (encoding.blockSize) { key("blockSize"); out << *encoding.blockSize; }
    out << '}';
  }
  void sequenceOptions(const SequenceOptions &options) {
    key("sequenceOptions");
    out << '[';
    bool comma = false;
    for (const auto &[kind, value] : options) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":" << int(kind) << ",\"value\":" << value << '}';
    }
    out << ']';
  }
  template <class Q> void auroraDsqlSequence(const BasicAuroraDsqlSequence<Q> &seq, const char *field) {
    key(field); out << "{\"range\":"; range(seq.origin);
    if (seq.explicitBigint) { key("explicitBigint"); range(*seq.explicitBigint); }
    if (seq.ownedBy) { key("ownedBy"); list(*seq.ownedBy); }
    if (!seq.identitySequenceName.empty()) { key("sequenceName"); list(seq.identitySequenceName); }
    if (!seq.identityOptions.empty()) sequenceOptions(seq.identityOptions);
    out << '}';
  }
  void auroraDsqlStorage(const AuroraDsqlColumnStorage &storage) {
    constexpr const char *modes[]{"PLAIN", "EXTERNAL", "EXTENDED", "MAIN", "DEFAULT"};
    key("auroraDsqlStorage");
    out << "{\"mode\":";
    value(std::string(modes[static_cast<std::size_t>(storage.mode)]));
    key("range"); range(storage.origin);
    out << '}';
  }
  template <class N, class Q> void column(const BasicColumnSpec<N, Q> &col) {
    out << "{\"name\":";
    value(col.name);
    key("type");
    type(col.type);
    postgresForeignOptions(col.postgresForeignOptions);
    key("nullable");
    value(col.nullable);
    key("default");
    out << col.defaultValue;
    key("defaultParenthesized");
    value(col.defaultParenthesized);
    key("generated");
    out << col.generated;
    key("identity");
    out << int(col.identity);
    if (col.mysqlNdbStorage) {
      key("mysqlNdbStorage");
      out << "{\"medium\":";
      value(std::string(mySqlNdbStorageMediumName(col.mysqlNdbStorage->medium)));
      key("range");
      range(col.mysqlNdbStorage->origin);
      out << '}';
    }
    if (col.mysqlNdbBlob) {
      const auto &blob = *col.mysqlNdbBlob;
      key("mysqlNdbBlob");
      out << "{\"range\":";
      range(blob.origin);
      if (blob.inlineBytes) { key("inlineBytes"); out << *blob.inlineBytes; }
      if (blob.maximumPartSize) { key("maximumPartSize"); value(*blob.maximumPartSize); }
      out << '}';
    }
    if (col.ksqlColumn && col.ksqlColumn->role != KsqlColumnRole::Value) {
      const auto &column = *col.ksqlColumn;
      constexpr const char *roles[]{"value", "key", "primary-key", "header", "headers"};
      key("ksqlColumn"); out << "{\"role\":";
      value(std::string(roles[static_cast<std::size_t>(column.role)]));
      if (column.role == KsqlColumnRole::Header) { key("header"); value(column.header); }
      key("range"); range(column.origin);
      out << '}';
    }
    if (col.sqlAnywhereNumbering) {
      const auto &spec = *col.sqlAnywhereNumbering;
      constexpr const char *modes[]{"identity", "auto-increment", "global-auto-increment"};
      key("sqlAnywhereNumbering");
      out << "{\"mode\":";
      value(std::string(modes[static_cast<std::size_t>(spec.mode)]));
      if (spec.partitionSize) { key("partitionSize"); out << *spec.partitionSize; }
      key("range"); range(spec.origin);
      out << '}';
    }
    if (col.auroraDsqlIdentity) auroraDsqlSequence(*col.auroraDsqlIdentity, "auroraDsqlIdentity");
    if (col.auroraDsqlStorage) auroraDsqlStorage(*col.auroraDsqlStorage);
    if (col.db2iSystemColumn) { key("db2iSystemColumn"); value(*col.db2iSystemColumn); }
    if (col.sapIqCardinality) {
      key("sapIqCardinality");
      out << "{\"distinctValues\":" << col.sapIqCardinality->distinctValues;
      key("range");
      range(col.sapIqCardinality->origin);
      out << '}';
    }
    if (col.autoRandom) {
      key("autoRandom");
      out << "{\"shardBits\":";
      if (col.autoRandom->shardBits) out << *col.autoRandom->shardBits; else out << "null";
      key("rangeBits");
      if (col.autoRandom->rangeBits) out << *col.autoRandom->rangeBits; else out << "null";
      key("origin");
      range(col.autoRandom->origin);
      out << '}';
    }
    key("identityStart");
    out << col.identityStart;
    key("identityIncrement");
    out << col.identityIncrement;
    if (col.hsqlDbBoundary) {
      key("hsqlDbBoundary"); out << "{\"role\":";
      value(std::string(col.hsqlDbBoundary->role == HsqlDbRowBoundary::Start ? "start" : "end"));
      key("range"); range(col.hsqlDbBoundary->origin);
      out << '}';
    }
    if (col.identityCycle) {
      key("identityCycle");
      value(*col.identityCycle);
    }
    key("stored");
    value(col.stored);
    if (col.manticoreText) {
      key("manticoreText");
      out << "{\"indexed\":";
      value(col.manticoreText->indexed);
      key("stored");
      value(col.manticoreText->stored);
      key("attribute");
      value(col.manticoreText->attribute);
      out << '}';
    }
    if (col.iotDbRole) {
      key("iotDbRole");
      const char *role = "";
      switch (*col.iotDbRole) {
      case IoTDbColumnRole::Time: role = "TIME"; break;
      case IoTDbColumnRole::Tag: role = "TAG"; break;
      case IoTDbColumnRole::Attribute: role = "ATTRIBUTE"; break;
      case IoTDbColumnRole::Field: role = "FIELD"; break;
      }
      value(std::string(role));
    }
    if (col.cnosDbRole) {
      constexpr const char *roles[]{"time", "tag", "field"};
      key("cnosDbRole");
      value(std::string(roles[static_cast<std::size_t>(*col.cnosDbRole)]));
    }
    if (col.cnosDbCodec) {
      key("codec");
      value(col.cnosDbCodec->name);
    }
    if (col.visibility) {
      key("visible");
      value(col.visibility->visible);
    }
    key("collation");
    list(col.collation);
    if (col.fireboltCompression) {
      const auto &compression = *col.fireboltCompression;
      key("fireboltCompression");
      out << "{\"range\":";
      range(compression.origin);
      if (compression.codec) { key("codec"); value(*compression.codec); }
      if (compression.level) { key("level"); out << *compression.level; }
      out << '}';
    }
    if (col.mppEncoding) { key("mppEncoding"); mppEncoding(*col.mppEncoding); }
    if (col.pinot) {
      const auto &role = *col.pinot;
      constexpr const char *names[]{"DIMENSION", "METRIC", "DATETIME"};
      key("pinot"); out << "{\"role\":";
      value(std::string(names[static_cast<std::size_t>(role.role)]));
      key("explicitRole"); value(role.explicitRole);
      key("multiValue"); value(role.multiValue);
      if (role.format) { key("format"); value(*role.format); }
      if (role.granularity) { key("granularity"); value(*role.granularity); }
      out << '}';
    }
    if (col.crateIndex) {
      const auto &index = *col.crateIndex;
      constexpr const char *kinds[]{"off", "plain", "fulltext"};
      key("crateIndex"); out << "{\"kind\":";
      value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
      if (index.analyzer) { key("analyzer"); value(*index.analyzer); }
      key("range"); range(index.origin);
      out << '}';
    }
    if (col.cqlStatic) {
      key("cqlStatic");
      value(true);
    }
    if (col.singleStoreSeriesTimestamp) {
      key("singleStoreSeriesTimestamp");
      range(*col.singleStoreSeriesTimestamp);
    }
    if (col.flinkMetadata) {
      key("flinkMetadata");
      out << "{\"key\":";
      value(col.flinkMetadata->key);
      key("virtual");
      value(col.flinkMetadata->virtualColumn);
      out << '}';
    }
    if (col.vastbaseCompression) {
      constexpr const char *modes[]{"DELTA", "PREFIX", "DICTIONARY", "NUMSTR", "NOCOMPRESS"};
      key("vastbaseCompression");
      value(std::string(modes[static_cast<unsigned>(*col.vastbaseCompression)]));
    }
    key("characterSet");
    list(col.characterSet);
    key("comment");
    value(col.comment);
    key("constraints");
    out << '[';
    bool comma = false;
    for (const auto &k : col.constraints) {
      if (comma)
        out << ',';
      comma = true;
      constraint(k);
    }
    out << ']';
    key("origin");
    range(col.origin);
    out << '}';
  }
  template <class Options> void indexOptions(const Options &options) {
    out << '[';
    for (std::size_t i = 0; i < options.size(); ++i) {
      if (i) out << ',';
      const auto &option = options[i];
      out << "{\"name\":";
      list(option.name);
      key("value");
      if (option.argument.kind == TokenKind::End) out << "null";
      else value(option.argument.value);
      out << '}';
    }
    out << ']';
  }
  void cqlOptions(const std::vector<CqlOptionEntry> &options) {
    out << '[';
    bool comma = false;
    for (const auto &option : options) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":";
      value(option.name);
      key("value"); value(option.value.value);
      key("range"); range(option.origin);
      out << '}';
    }
    out << ']';
  }
  void db2zTable(const Db2zTableOptions &table) {
    const auto identifier = [&](const Db2zIdentifier &name) {
      out << "{\"name\":";
      value(name.name);
      key("range"); range(name.origin);
      out << '}';
    };
    const auto option = [&](const char *name, const auto &setting, auto emit) {
      if (!setting) return;
      key(name);
      out << "{\"value\":";
      emit(setting->value);
      key("range"); range(setting->origin);
      out << '}';
    };
    const auto boolean = [&](bool enabled) { value(enabled); };
    key("db2zTable");
    out << "{\"location\":";
    if (table.location) {
      constexpr const char *kinds[]{"unqualified", "database", "tablespace"};
      out << "{\"kind\":";
      value(std::string(kinds[static_cast<unsigned>(table.location->kind)]));
      if (table.location->database) { key("database"); identifier(*table.location->database); }
      if (table.location->target) { key("target"); identifier(*table.location->target); }
      key("range"); range(table.location->origin);
      out << '}';
    } else {
      out << "null";
    }
    if (table.encoding) {
      constexpr const char *encodings[]{"ascii", "ebcdic", "unicode"};
      key("encoding");
      out << "{\"scheme\":";
      value(std::string(encodings[static_cast<unsigned>(table.encoding->scheme)]));
      key("range"); range(table.encoding->origin);
      out << '}';
    }
    if (table.editProcedure) {
      key("editProcedure");
      out << "{\"program\":";
      identifier(table.editProcedure->program);
      option("rowAttributes", table.editProcedure->rowAttributes, boolean);
      out << '}';
    }
    if (table.validationProcedure) {
      key("validationProcedure");
      identifier(*table.validationProcedure);
    }
    option("obid", table.obid, [&](std::uint64_t id) { out << id; });
    option("audit", table.audit, [&](Db2zTableAudit audit) {
      constexpr const char *audits[]{"none", "changes", "all"};
      value(std::string(audits[static_cast<unsigned>(audit)]));
    });
    option("restrictOnDrop", table.restrictOnDrop, boolean);
    option("dataCapture", table.dataCapture, boolean);
    option("logged", table.logged, boolean);
    option("volatile", table.volatileTable, boolean);
    option("append", table.append, boolean);
    out << '}';
  }
  template <class N, class Q> void ddl(const BasicDdl<N, Q> &d) {
    out << "{\"object\":";
    value(std::string(objectKindName(d.object)));
    key("name");
    list(d.name);
    if (d.db2zTable) db2zTable(*d.db2zTable);
    if (d.db2iObject) {
      const auto &options = *d.db2iObject;
      key("db2iObject");
      out << "{\"systemName\":";
      value(options.systemName);
      if (options.recordFormat) { key("recordFormat"); value(*options.recordFormat); }
      if (options.volatileTable) { key("volatile"); value(*options.volatileTable); }
      out << '}';
    }
    if (d.postgresEnumLabels) {
      key("enumLabels");
      out << '[';
      bool first = true;
      for (const auto &label : *d.postgresEnumLabels) {
        if (!first) out << ',';
        first = false;
        out << "{\"value\":";
        value(label.value);
        key("origin");
        range(label.origin);
        out << '}';
      }
      out << ']';
    }
    if (d.postgresTypeAlter) {
      key("postgresTypeAlter");
      out << "{\"action\":";
      std::visit([&](const auto &change) {
        using Change = std::decay_t<decltype(change)>;
        if constexpr (std::is_same_v<Change, PgTypeRename<N>>) {
          value(std::string("rename"));
          key("newName"); value(change.newName);
        } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<N>>) {
          value(std::string("set-schema"));
          key("schema"); value(change.schema);
        } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<N>>) {
          value(std::string("owner"));
          key("ownerKind"); out << int(change.kind);
          if (change.name) { key("owner"); value(*change.name); }
        } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
          value(std::string(change.action == PgEnumValueAction::Rename ? "rename-value" : "add-value"));
          key("label"); value(change.label.value);
          key("labelOrigin"); range(change.label.origin);
          if (change.existing) {
            key("existing"); value(change.existing->value);
            key("existingOrigin"); range(change.existing->origin);
            if (change.action != PgEnumValueAction::Rename) {
              key("placement");
              value(std::string(change.action == PgEnumValueAction::InsertBefore ? "before" : "after"));
            }
          }
          key("ifNotExists"); value(change.ifNotExists);
        } else {
          value(std::string("attributes"));
          key("attributes");
          out << '[';
          bool first = true;
          for (const auto &attribute : change) {
            if (!first) out << ',';
            first = false;
            out << "{\"action\":";
            switch (attribute.action) {
            case PgTypeAttributeAction::Add: value(std::string("add")); break;
            case PgTypeAttributeAction::Drop: value(std::string("drop")); break;
            case PgTypeAttributeAction::Retype: value(std::string("retype")); break;
            case PgTypeAttributeAction::Rename: value(std::string("rename")); break;
            }
            key("attribute"); value(attribute.attribute);
            if (attribute.newName) { key("newName"); value(*attribute.newName); }
            if (attribute.type) { key("type"); type(*attribute.type); }
            if (!attribute.collation.empty()) { key("collation"); list(attribute.collation); }
            key("ifExists"); value(attribute.ifExists);
            key("behavior"); out << int(attribute.behavior);
            key("origin"); range(attribute.origin);
            out << '}';
          }
          out << ']';
        }
      }, *d.postgresTypeAlter);
      out << '}';
    }
    if (d.duckDbMacro) {
      key("duckDbMacro");
      out << "{\"table\":" << (d.duckDbMacro->table ? "true" : "false")
          << ",\"functionKeyword\":" << (d.duckDbMacro->functionKeyword ? "true" : "false")
          << ",\"parameters\":[";
      bool first = true;
      for (const auto &parameter : d.duckDbMacro->parameters) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(parameter.name);
        if (parameter.type) {
          key("type");
          type(*parameter.type);
        }
        key("defaultValue");
        out << parameter.defaultValue;
        key("origin");
        range(parameter.origin);
        out << '}';
      }
      out << "]}";
    }
    key("indexedTable");
    list(d.indexedTable);
    key("indexMethod");
    list(d.indexMethod);
    if (d.mysqlIndexMethod != TableIndexMethod::Default) {
      key("mysqlIndexMethod");
      value(std::string(d.mysqlIndexMethod == TableIndexMethod::Btree ? "BTREE" : "HASH"));
    }
    if (d.mysqlIndexComment) {
      key("mysqlIndexComment");
      value(*d.mysqlIndexComment);
    }
    if (!d.mysqlAlterDirectives.empty()) {
      key("mysqlAlterDirectives");
      out << '[';
      bool first = true;
      for (const auto &directive : d.mysqlAlterDirectives) {
        if (!first) out << ',';
        first = false;
        out << '{';
        if (const auto *algorithm = std::get_if<MySqlAlterAlgorithm>(&directive.value)) {
          out << "\"algorithm\":";
          value(std::string(mysqlAlterAlgorithmName(*algorithm)));
        } else {
          out << "\"lock\":";
          value(std::string(mysqlAlterLockName(std::get<MySqlAlterLock>(directive.value))));
        }
        key("origin"); range(directive.origin);
        out << '}';
      }
      out << ']';
    }
    if (d.sqlServerAlterIndex) {
      const auto &action = *d.sqlServerAlterIndex;
      key("sqlServerAlterIndex");
      out << "{\"action\":";
      value(std::string(sqlServerIndexActionName(action.action)));
      key("allPartitions"); value(action.allPartitions);
      key("partition"); out << action.partition;
      key("resumable"); value(action.resumable);
      key("options"); out << '[';
      bool first = true;
      for (const auto &option : action.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"kind\":";
        value(std::string(sqlServerIndexOptionName(option.kind)));
        key("value");
        if (option.kind == SqlServerIndexOptionKind::WaitAtLowPriority) out << "null";
        else if (const auto *toggle = std::get_if<bool>(&option.value)) value(*toggle);
        else if (const auto *number = std::get_if<unsigned>(&option.value)) out << *number;
        else value(std::string(sqlServerIndexCompressionName(std::get<SqlServerIndexCompression>(option.value))));
        if (option.minutes) { key("minutes"); value(true); }
        if (option.wait) {
          key("wait"); out << "{\"duration\":" << option.wait->duration;
          key("minutes"); value(option.wait->minutes);
          key("abort"); value(std::string(sqlServerIndexWaitAbortName(option.wait->abort)));
          out << '}';
        }
        if (!option.partitions.empty()) {
          key("partitions"); out << '[';
          bool firstPartition = true;
          for (const auto &partition : option.partitions) {
            if (!firstPartition) out << ',';
            firstPartition = false;
            out << '[' << partition.first;
            if (partition.second) out << ',' << *partition.second;
            out << ']';
          }
          out << ']';
        }
        key("origin"); range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    key("likeTable");
    list(d.likeTable);
    if (d.virtualTable) {
      key("virtualTable");
      out << "{\"module\":";
      value(d.virtualTable->module);
      key("argumentList");
      value(d.virtualTable->argumentList);
      key("arguments");
      out << '[';
      for (std::size_t i = 0; i < d.virtualTable->arguments.size(); ++i) {
        if (i) out << ',';
        const auto &arg = d.virtualTable->arguments[i];
        out << "{\"payload\":";
        value(arg.payload);
        key("origin");
        range(arg.origin);
        out << '}';
      }
      out << "]}";
    }
    key("names");
    out << '[';
    bool comma = false;
    for (const auto &n : d.names) {
      if (comma)
        out << ',';
      comma = true;
      list(n);
    }
    out << ']';
    key("renames");
    out << '[';
    comma = false;
    for (const auto &pair : d.renames) {
      if (comma)
        out << ',';
      comma = true;
      out << "{\"from\":";
      list(pair.first);
      key("to");
      list(pair.second);
      out << '}';
    }
    out << ']';
    key("columns");
    list(d.columns);
    key("includeColumns");
    list(d.includeColumns);
    key("definitions");
    out << '[';
    comma = false;
    for (const auto &col : d.definitions) {
      if (comma)
        out << ',';
      comma = true;
      column(col);
    }
    out << ']';
    key("constraints");
    out << '[';
    comma = false;
    for (const auto &k : d.constraints) {
      if (comma)
        out << ',';
      comma = true;
      constraint(k);
    }
    out << ']';
    key("actions");
    out << '[';
    comma = false;
    for (const auto &a : d.actions) {
      if (comma)
        out << ',';
      comma = true;
      out << "{\"kind\":" << int(a.kind);
      if (a.kind == AlterKind::PostgresTriggerMode || a.kind == AlterKind::PostgresRuleMode) {
        out << ",\"fireMode\":" << int(a.fireMode);
        if (a.kind == AlterKind::PostgresTriggerMode)
          out << ",\"triggerSelector\":" << int(a.triggerSelector);
      }
      postgresForeignOptions(a.postgresForeignOptions);
      if (a.auroraDsqlStorage) auroraDsqlStorage(*a.auroraDsqlStorage);
      if (a.cnosDbCodec) {
        key("cnosDbCodec"); value(a.cnosDbCodec->name);
        key("cnosDbCodecRange"); range(a.cnosDbCodec->origin);
      }
      if (a.auroraDsqlDeferrable) { key("deferrable"); value(a.auroraDsqlDeferrable); }
      if (a.auroraDsqlInitiallyDeferred) { key("initiallyDeferred"); value(a.auroraDsqlInitiallyDeferred); }
      if (a.kind == AlterKind::PostgresReplicaIdentity)
        out << ",\"replicaIdentity\":" << int(a.replicaIdentity);
      key("name");
      value(a.name);
      key("newName");
      value(a.newName);
      key("column");
      if (a.column)
        column(*a.column);
      else
        out << "null";
      if (a.columnVisibility) {
        key("columnVisible");
        value(a.columnVisibility->visible);
      }
      key("constraint");
      if (a.constraint)
        constraint(*a.constraint);
      else
        out << "null";
      key("type");
      if (a.type)
        type(*a.type);
      else
        out << "null";
      key("value");
      out << a.value;
      key("defaultParenthesized");
      value(a.defaultParenthesized);
      key("nullable");
      value(a.nullable);
      key("dropBehavior");
      out << int(a.dropBehavior);
      key("ifExists");
      value(a.ifExists);
      key("ifNotExists");
      value(a.ifNotExists);
      if (a.index) {
        key("index");
        tableIndex(*a.index);
      }
      if (a.indexVisibility) mysqlIndexVisibility(*a.indexVisibility);
      key("origin");
      range(a.origin);
      out << '}';
    }
    out << ']';
    key("keys");
    out << '[';
    comma = false;
    for (const auto &k : d.keys) {
      if (comma)
        out << ',';
      comma = true;
      out << "{\"expression\":" << k.expression
          << ",\"prefixLength\":" << k.prefixLength << ",\"nulls\":";
      value(k.nulls);
      out << ",\"descending\":";
      value(k.descending);
      if (k.mysqlExpressionKey) {
        key("mysqlExpressionKey");
        value(true);
      }
      if (k.mysqlNdbIgnoredPrefix) {
        key("mysqlNdbIgnoredPrefix");
        out << k.mysqlNdbIgnoredPrefix;
      }
      if (k.yugabyteOrder != YugabyteIndexOrder::Implicit) {
        key("yugabyteOrder");
        value(std::string(k.yugabyteOrder == YugabyteIndexOrder::Hash ? "HASH" :
                          k.yugabyteOrder == YugabyteIndexOrder::Ascending ? "ASC" : "DESC"));
      }
      if (k.yugabyteHashGroupSize) {
        key("yugabyteHashGroupSize");
        out << k.yugabyteHashGroupSize;
      }
      if (!k.collation.empty()) {
        key("collation");
        list(k.collation);
        key("collationOrigin");
        range(k.collationOrigin);
      }
      if (!k.operatorClass.empty()) {
        key("operatorClass");
        list(k.operatorClass);
        key("operatorClassOptions");
        indexOptions(k.operatorClassOptions);
      }
      out << '}';
    }
    out << ']';
    if (d.postgresIndexConcurrently) {
      key("indexConcurrently");
      value(true);
    }
    if (d.yugabyteIndexNonconcurrently) {
      key("yugabyteIndexNonconcurrently");
      value(true);
    }
    if (d.postgresRefresh) {
      key("postgresRefresh");
      out << "{\"concurrently\":";
      value(d.postgresRefresh->concurrently);
      key("withData"); value(d.postgresRefresh->withData);
      key("range"); range(d.postgresRefresh->origin);
      out << '}';
    }
    if (d.oraclePartition) oraclePartition(*d.oraclePartition);
    if (d.oraclePartitionOperation) oraclePartitionOperation(*d.oraclePartitionOperation);
    if (d.postgresPartition) {
      key("postgresPartition");
      const auto &partition = *d.postgresPartition;
      out << "{\"strategy\":";
      value(std::string(pgPartitionStrategyName(partition.strategy)));
      out << ",\"keys\":[";
      bool keyComma = false;
      for (const auto &part : partition.keys) {
        if (keyComma) out << ',';
        keyComma = true;
        out << "{\"column\":";
        value(part.column);
        out << ",\"expression\":" << part.expression << ",\"collation\":";
        list(part.collation);
        out << ",\"operatorClass\":";
        list(part.operatorClass);
        out << '}';
      }
      out << "]}";
    }
    if (d.postgresPartitionLink) {
      const auto &link = *d.postgresPartitionLink;
      key("postgresPartitionLink");
      out << "{\"action\":" << int(link.action) << ",\"relation\":";
      list(link.relation);
      if (link.polarSkipConstraintValidation) {
        key("polarSkipConstraintValidation");
        range(*link.polarSkipConstraintValidation);
      }
      if (link.bounds) {
        const auto &bounds = *link.bounds;
        out << ",\"bounds\":{\"kind\":" << int(bounds.kind);
        if (bounds.kind == PgPartitionBoundKind::Hash)
          out << ",\"modulus\":" << bounds.modulus << ",\"remainder\":" << bounds.remainder;
        const auto endpoint = [&](const char *label, const auto &values) {
          if (values.empty()) return;
          key(label);
          out << '[';
          bool comma = false;
          for (const auto &datum : values) {
            if (comma) out << ',';
            comma = true;
            out << "{\"kind\":" << int(datum.kind) << ",\"expression\":" << datum.expression << '}';
          }
          out << ']';
        };
        endpoint("lower", bounds.lower);
        endpoint("upper", bounds.upper);
        out << '}';
      }
      out << '}';
    }
    if (d.postgresAlterScope != PgAlterTableScope::Implicit)
      out << ",\"postgresAlterScope\":" << int(d.postgresAlterScope);
    if (d.postgresIndexOnly) {
      key("indexOnly");
      value(true);
    }
    if (d.postgresIndexDescendants) {
      key("indexDescendants");
      value(true);
    }
    if (d.postgresIndexNullsDistinct) {
      key("indexNullsDistinct");
      value(*d.postgresIndexNullsDistinct);
    }
    if (!d.postgresIndexStorage.empty()) {
      key("indexStorage");
      indexOptions(d.postgresIndexStorage);
    }
    if (d.oracleIndex) {
      const auto &index = *d.oracleIndex;
      key("oracleIndex");
      out << "{\"operation\":"; value(std::string(oracleIndexOperationName(index.operation)));
      key("range"); range(index.origin);
      key("bitmap"); value(index.bitmap);
      if (index.partition) {
        key("partition"); value(*index.partition);
        key("subpartition"); value(index.subpartition);
      }
      if (index.rename) { key("rename"); value(*index.rename); }
      key("options"); out << '[';
      bool comma = false;
      for (const auto &option : index.options) {
        if (comma) out << ',';
        comma = true;
        out << "{\"kind\":"; value(std::string(oracleIndexOptionName(option.kind)));
        key("value");
        std::visit([&](const auto &setting) {
          using Value = std::decay_t<decltype(setting)>;
          if constexpr (std::is_same_v<Value, std::monostate>) value(true);
          else if constexpr (std::is_same_v<Value, unsigned>) out << setting;
          else if constexpr (std::is_same_v<Value, OracleIndexParallel>) {
            out << "{\"mode\":" << int(setting.mode);
            if (setting.degree) { key("degree"); out << setting.degree; }
            out << '}';
          } else if constexpr (std::is_same_v<Value, OracleIndexCompression>) {
            out << "{\"mode\":"; value(std::string(oracleIndexCompressionName(setting.mode)));
            if (setting.prefix) { key("prefix"); out << *setting.prefix; }
            out << '}';
          } else value(setting);
        }, option.value);
        key("range"); range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.oracleDomainIndex) {
      const auto &index = *d.oracleDomainIndex;
      key("oracleDomainIndex");
      out << "{\"type\":"; list(index.type);
      key("range"); range(index.origin);
      key("local"); value(index.local);
      key("online"); value(index.online);
      key("unusable"); value(index.unusable);
      key("parallelism"); out << int(index.parallelism);
      if (index.degree) { key("degree"); out << index.degree; }
      if (index.parameters) { key("parameters"); value(*index.parameters); }
      key("filterColumns"); out << '[';
      for (std::size_t i = 0; i < index.filterColumns.size(); ++i) {
        if (i) out << ',';
        out << index.filterColumns[i];
      }
      out << ']';
      key("orderColumns"); out << '[';
      bool comma = false;
      for (const auto &order : index.orderColumns) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":" << order.column;
        key("descending"); value(order.descending);
        out << '}';
      }
      out << ']';
      key("partitions"); out << '[';
      comma = false;
      for (const auto &partition : index.partitions) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":"; value(partition.name);
        key("range"); range(partition.origin);
        if (partition.parameters) { key("parameters"); value(*partition.parameters); }
        out << '}';
      }
      out << "]}";
    }
    if (d.mysqlSpecialIndex) mysqlSpecialIndex(*d.mysqlSpecialIndex);
    if (d.mysqlIndexVisibility) mysqlIndexVisibility(*d.mysqlIndexVisibility);
    key("tableIndexes");
    out << '[';
    comma=false;
    for (const auto &index:d.tableIndexes) {
      if (comma) out << ',';
      comma=true;
      tableIndex(index);
    }
    out << ']';
    if (!d.sqlServerLocalIndexes.empty()) {
      key("sqlServerLocalIndexes");
      out << '[';
      bool separator = false;
      for (const auto &index : d.sqlServerLocalIndexes) {
        if (separator) out << ',';
        separator = true;
        out << "{\"name\":"; value(index.name);
        key("range"); range(index.origin);
        key("unique"); value(index.unique);
        key("explicitKeys"); value(index.explicitKeys);
        if (index.hashBuckets) { key("hashBuckets"); out << index.hashBuckets->count; }
        if (index.clustering != PrimaryKeyClustering::Unspecified) {
          key("clustering"); value(std::string(index.clustering == PrimaryKeyClustering::Clustered ? "clustered" : "nonclustered"));
        }
        if (index.inlineColumn) { key("inlineColumn"); out << *index.inlineColumn; }
        const auto columns = [&](const char *field, const auto &items) {
          key(field);
          out << '[';
          bool comma = false;
          for (const auto &column : items) {
            if (comma) out << ',';
            comma = true;
            out << "{\"column\":"; value(column.name);
            key("range"); range(column.origin);
            if (column.descending) { key("descending"); value(*column.descending); }
            out << '}';
          }
          out << ']';
        };
        columns("keys", index.keys);
        if (!index.included.empty()) columns("included", index.included);
        out << '}';
      }
      out << ']';
    }
    if (d.sqlServerMemoryOptimization) {
      key("sqlServerMemoryOptimized"); value(d.sqlServerMemoryOptimization->enabled);
      key("sqlServerMemoryOptimizationRange"); range(d.sqlServerMemoryOptimization->origin);
    }
    key("truncateTargets");
    out << '[';
    comma = false;
    for (const auto &target : d.truncateTargets) {
      if (comma)
        out << ',';
      comma = true;
      out << "{\"name\":";
      list(target.name);
      key("only");
      value(target.only);
      key("descendants");
      value(target.descendants);
      out << '}';
    }
    out << ']';
    key("predicate");
    out << d.predicate;
    key("commentValue");
    out << d.commentValue;
    if (d.commentColumn) {
      key("commentColumn");
      value(*d.commentColumn);
    }
    if (!d.routineIdentities.empty()) {
      key("routineIdentities");
      out << '[';
      for (std::size_t i = 0; i < d.routineIdentities.size(); ++i) {
        if (i) out << ',';
        const auto &signature = d.routineIdentities[i];
        if (!signature) { out << "null"; continue; }
        out << '[';
        for (std::size_t j = 0; j < signature->arguments.size(); ++j) {
          if (j) out << ',';
          const auto &argument = signature->arguments[j];
          out << "{\"mode\":" << int(argument.mode);
          if (argument.name) { key("name"); value(*argument.name); }
          key("type");
          type(argument.type);
          out << '}';
        }
        out << ']';
      }
      out << ']';
    }
    key("ifExists");
    value(d.ifExists);
    key("ifNotExists");
    value(d.ifNotExists);
    key("orReplace");
    value(d.orReplace);
    key("temporary");
    value(d.temporary);
    key("globalTemporary");
    value(d.globalTemporary);
    key("unlogged");
    value(d.unlogged);
    key("unique");
    value(d.unique);
    if (d.globalIndex) {
      key("globalIndex");
      value(true);
    }
    key("withNoData");
    value(d.withNoData);
    if (const auto &settings = d.timescaleContinuousAggregate) {
      key("timescaleContinuousAggregate");
      out << "{\"continuous\":true";
      if (settings->materializedOnly) { key("materializedOnly"); value(*settings->materializedOnly); }
      if (settings->createGroupIndexes) { key("createGroupIndexes"); value(*settings->createGroupIndexes); }
      out << ",\"range\":[" << settings->origin.begin << ',' << settings->origin.end << "]}";
    }
    key("purge");
    value(d.purge);
    key("truncateOnly");
    value(d.truncateOnly);
    key("truncateDescendants");
    value(d.truncateDescendants);
    key("restartIdentity");
    value(d.restartIdentity);
    key("reuseStorage");
    value(d.reuseStorage);
    key("dropBehavior");
    out << int(d.dropBehavior);
    key("engine");
    value(d.engine);
    key("characterSet");
    value(d.characterSet);
    key("collation");
    value(d.collation);
    key("tablespace");
    value(d.tablespace);
    key("onCommit");
    value(d.onCommit);
    key("viewCheck");
    value(d.viewCheck);
    if (d.postgresForeignTable) {
      const auto &table = *d.postgresForeignTable;
      key("postgresForeignTable");
      out << "{\"server\":";
      value(table.server);
      key("parents");
      out << '[';
      for (std::size_t i = 0; i < table.parents.size(); ++i) {
        if (i) out << ',';
        list(table.parents[i]);
      }
      out << ']';
      postgresForeignOptions(table.options);
      out << '}';
    }
    if (d.postgresNamespace) {
      const auto &ns = *d.postgresNamespace;
      key("postgresNamespace");
      out << "{\"action\":";
      value(std::string(postgresNamespaceActionName(ns.action)));
      key("inferredSchemaName"); value(ns.inferredSchemaName);
      key("newName"); value(ns.newName);
      key("tablespace"); value(ns.tablespace);
      key("elements");
      out << '[';
      for (std::size_t index = 0; index < ns.elements.size(); ++index) {
        if (index) out << ',';
        out << ns.elements[index];
      }
      out << ']';
      if (ns.owner) {
        key("owner");
        out << "{\"kind\":" << int(ns.owner->kind);
        key("name"); value(ns.owner->name);
        key("origin"); range(ns.owner->origin);
        out << '}';
      }
      key("options");
      out << '[';
      for (std::size_t index = 0; index < ns.options.size(); ++index) {
        if (index) out << ',';
        const auto &option = ns.options[index];
        out << "{\"name\":";
        value(std::string(postgresDatabaseOption(option.kind).name));
        key("value");
        std::visit([&](const auto &setting) {
          using Value = std::decay_t<decltype(setting)>;
          if constexpr (std::is_same_v<Value, std::monostate>) out << "null";
          else if constexpr (std::is_same_v<Value, PgDatabaseNameValue<NamePart>> ||
                             std::is_same_v<Value, PgDatabaseNameValue<std::string>>) value(setting.name);
          else if constexpr (std::is_same_v<Value, std::int64_t>) out << setting;
          else if constexpr (std::is_same_v<Value, OpenGaussMode>) value(std::string(openGaussModeName(setting)));
          else value(setting);
        }, option.value);
        key("origin"); range(option.origin);
        out << '}';
      }
      out << ']';
      if (ns.setting) {
        key("setting");
        if (const auto *setting = std::get_if<PgRuntimeSetting>(&*ns.setting)) {
          out << "{\"action\":" << int(setting->action) << ",\"form\":" << int(setting->form);
          key("parameter"); list(setting->parameter);
          key("values");
          out << '[';
          for (std::size_t index = 0; index < setting->values.size(); ++index) {
            if (index) out << ',';
            const auto &argument = setting->values[index];
            out << "{\"kind\":" << int(argument.kind);
            key("value"); value(argument.value);
            key("intervalFields"); out << int(argument.intervalFields);
            key("intervalPrecision"); if (argument.intervalPrecision) out << *argument.intervalPrecision; else out << "null";
            key("origin"); range(argument.origin);
            out << '}';
          }
          out << "]}";
        } else if (const auto *path = std::get_if<PgSearchPath>(&*ns.setting)) {
          out << "{\"searchPathAction\":" << int(path->action);
          key("default"); value(path->useDefault);
          key("schemas");
          out << '[';
          for (std::size_t index = 0; index < path->schemas.size(); ++index) {
            if (index) out << ',';
            out << "{\"name\":";
            value(path->schemas[index].name);
            key("numeric"); value(path->schemas[index].numeric);
            out << '}';
          }
          out << "]}";
        } else {
          out << "{\"fromCurrent\":";
          list(std::get<PgRoleSettingFromCurrent>(*ns.setting).parameter);
          out << '}';
        }
      }
      key("origin"); range(ns.origin);
      out << '}';
    }
    if (d.oracleView) {
      const auto &view = *d.oracleView;
      key("oracleView");
      out << "{\"action\":";
      value(std::string(oracleViewActionName(view.action)));
      key("force"); value(view.force);
      key("editionable"); value(view.editionable);
      key("editioning");
      value(view.editioning);
      key("bequeathCurrentUser"); value(view.bequeathCurrentUser);
      if (view.restriction) {
        key("restriction");
        value(std::string(*view.restriction == OracleViewRestriction::ReadOnly ? "READ ONLY" : "CHECK OPTION"));
      }
      key("constraint"); value(view.constraint);
      if (view.build) {
        key("build");
        value(std::string(oracleMaterializedBuildName(*view.build)));
      }
      key("tablespace"); value(view.tablespace);
      key("reducedPrecision"); value(view.reducedPrecision);
      key("usingIndex"); value(view.usingIndex);
      key("queryRewrite"); value(view.queryRewrite);
      if (view.refresh) {
        key("refresh");
        value(std::string(oracleMaterializedRefreshName(*view.refresh)));
      }
      if (view.timing) {
        key("timing");
        value(std::string(oracleRefreshTimingName(*view.timing)));
      }
      if (view.refreshIdentity) {
        key("refreshIdentity");
        value(std::string(*view.refreshIdentity == OracleMaterializedIdentity::RowId ? "ROWID" : "PRIMARY KEY"));
      }
      if (!view.deferredDiagnostics.empty()) {
        key("deferredDiagnostics");
        out << '[';
        for (std::size_t i = 0; i < view.deferredDiagnostics.size(); ++i) {
          if (i) out << ',';
          const auto &diagnostic = view.deferredDiagnostics[i];
          out << "{\"code\":" << int(diagnostic.code);
          key("origin");
          range(diagnostic.range);
          key("message");
          value(diagnostic.message);
          out << '}';
        }
        out << ']';
      }
      key("origin");
      range(view.origin);
      out << '}';
    }
    if (d.sqlServerCreateOrAlter) { key("sqlServerCreateOrAlter"); value(true); }
    if (!d.sqlServerViewAttributes.empty()) {
      key("sqlServerViewAttributes");
      out << '[';
      for (std::size_t index = 0; index < d.sqlServerViewAttributes.size(); ++index) {
        if (index) out << ',';
        value(std::string(sqlServerViewAttributeName(d.sqlServerViewAttributes[index])));
      }
      out << ']';
    }
    if (d.mysqlViewOptions) {
      const auto &header = *d.mysqlViewOptions;
      key("mysqlViewOptions");
      out << "{\"algorithm\":";
      value(std::string(mysqlViewAlgorithmName(header.algorithm)));
      out << ",\"security\":";
      value(std::string(mysqlViewSecurityName(header.security)));
      if (header.definer) {
        out << ",\"definer\":{\"currentUser\":";
        value(header.definer->currentUser);
        out << ",\"user\":";
        value(header.definer->user);
        out << ",\"host\":";
        value(header.definer->host);
        out << '}';
      }
      out << '}';
    }
    if (d.mysqlLoadableFunction) {
      const auto &function=*d.mysqlLoadableFunction;
      key("mysqlLoadableFunction");
      out << "{\"result\":";
      value(std::string(mysqlLoadableResultName(function.result)));
      out << ",\"aggregate\":";
      value(function.aggregate);
      out << ",\"library\":";
      value(function.library);
      out << '}';
    }
    key("tableComment");
    value(d.tableComment);
    if (!d.mysqlStorageOptions.empty()) {
      key("mysqlStorageOptions");
      out << '[';
      bool first = true;
      for (const auto &option : d.mysqlStorageOptions) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(option.name);
        key("value");
        value(option.value);
        key("quoted");
        value(option.kind == TokenKind::String);
        out << '}';
      }
      out << ']';
    }
    if (d.mysqlNdbStorage) {
      const auto &storage = *d.mysqlNdbStorage;
      key("mysqlNdbStorage");
      out << "{\"tablespace\":";
      value(storage.tablespace);
      key("tablespaceRange");
      range(storage.tablespaceOrigin);
      if (storage.storage) {
        key("medium");
        value(std::string(mySqlNdbStorageMediumName(storage.storage->medium)));
        key("mediumRange");
        range(storage.storage->origin);
      }
      out << '}';
    }
    if (d.mysqlNdbTable) {
      const auto &ndb = *d.mysqlNdbTable;
      key("mysqlNdbTable");
      out << "{\"range\":";
      range(ndb.origin);
      if (ndb.deprecatedPartitioning) { key("deprecatedPartitioning"); value(true); }
      if (ndb.noLogging) { key("noLogging"); value(*ndb.noLogging); }
      if (ndb.readBackup) { key("readBackup"); value(*ndb.readBackup); }
      if (ndb.fullyReplicated) { key("fullyReplicated"); value(*ndb.fullyReplicated); }
      if (ndb.partitionBalance) {
        constexpr const char *schemes[]{"FOR_RP_BY_NODE", "FOR_RA_BY_NODE", "FOR_RP_BY_LDM", "FOR_RA_BY_LDM",
                                        "FOR_RA_BY_LDM_X_2", "FOR_RA_BY_LDM_X_3", "FOR_RA_BY_LDM_X_4"};
        key("partitionBalance");
        value(std::string(schemes[static_cast<std::size_t>(*ndb.partitionBalance)]));
      }
      out << '}';
    }
    if (d.damengAutoIncrementStart) {
      key("damengAutoIncrementStart");
      out << *d.damengAutoIncrementStart;
    }
    if (d.yellowbrickLayout) {
      const auto &layout = *d.yellowbrickLayout;
      key("yellowbrickLayout");
      out << "{\"distributionColumn\":";
      value(layout.distributionColumn);
      if (layout.placement) {
        key("placement");
        out << static_cast<unsigned>(*layout.placement);
      }
      key("orderColumns"); list(layout.orderColumns);
      key("clustered"); value(layout.clustered);
      key("withData"); value(layout.withData);
      key("distributionRange"); range(layout.distributionOrigin);
      key("orderRange"); range(layout.orderOrigin);
      if (!layout.partitions.empty()) {
        key("partitionRange"); range(layout.partitionOrigin);
        key("partitions");
        out << '[';
        bool comma = false;
        for (const auto &entry : layout.partitions) {
          if (comma) out << ',';
          comma = true;
          out << "{\"column\":";
          value(entry.column);
          if (entry.buckets) {
            key("buckets"); out << *entry.buckets;
          } else {
            key("start"); out << entry.start;
            key("end"); out << entry.end;
            key("step"); out << entry.step;
          }
          key("outside"); value(entry.outside);
          key("nulls"); value(entry.nulls);
          key("range"); range(entry.origin);
          out << '}';
        }
        out << ']';
      }
      out << '}';
    }
    if (d.sapAseSelectInto) {
      key("sapAseSelectInto");
      out << "{\"segment\":";
      value(d.sapAseSelectInto->segment);
      if (d.sapAseSelectInto->logging) {
        out << ",\"logging\":";
        value(std::string(*d.sapAseSelectInto->logging == SapAseDmlLogging::Full ? "FULL" : "MINIMAL"));
      }
      out << ",\"range\":";
      range(d.sapAseSelectInto->origin);
      out << '}';
    }
    if (d.auroraDsqlAsync) {
      key("auroraDsqlAsync");
      range(*d.auroraDsqlAsync);
    }
    if (d.sapIqIndex) {
      const auto &index = *d.sapIqIndex;
      key("sapIqIndex");
      out << "{\"kind\":";
      value(std::string(sapIqIndexKindName(index.kind)));
      key("explicitKind");
      value(index.explicitKind);
      if (index.notifyRows) { key("notifyRows"); out << *index.notifyRows; }
      if (index.delimiters) { key("delimiters"); value(*index.delimiters); }
      if (index.wordLimit) { key("wordLimit"); out << *index.wordLimit; }
      key("range");
      range(index.origin);
      out << '}';
    }
    if (d.sapIqRlvStore) {
      key("sapIqRlvStore");
      value(*d.sapIqRlvStore);
    }
    if (d.sapAseTableLock) {
      key("sapAseTableLock");
      out << "{\"scheme\":";
      switch (d.sapAseTableLock->scheme) {
      case SapAseLockScheme::AllPages: value(std::string("ALLPAGES")); break;
      case SapAseLockScheme::DataPages: value(std::string("DATAPAGES")); break;
      case SapAseLockScheme::DataRows: value(std::string("DATAROWS")); break;
      }
      out << ",\"range\":";
      range(d.sapAseTableLock->origin);
      out << '}';
    }
    if (d.athenaPartitionChange) {
      const auto &change = *d.athenaPartitionChange;
      key("athenaPartitionChange");
      out << "{\"action\":" << static_cast<unsigned>(change.action);
      key("guarded"); value(change.guarded);
      key("partitions"); out << '[';
      for (std::size_t i = 0; i < change.partitions.size(); ++i) {
        if (i) out << ',';
        const auto &partition = change.partitions[i];
        out << "{\"location\":"; value(partition.location);
        key("locationOrigin"); range(partition.locationOrigin);
        key("origin"); range(partition.origin);
        key("keys"); out << '[';
        for (std::size_t j = 0; j < partition.keys.size(); ++j) {
          if (j) out << ',';
          const auto &entry = partition.keys[j];
          out << "{\"column\":"; value(entry.column);
          key("value"); out << entry.value;
          key("origin"); range(entry.origin);
          out << '}';
        }
        out << "]}";
      }
      out << ']';
      key("origin"); range(change.origin);
      out << '}';
    }
    if (d.athenaTable) {
      const auto &table = *d.athenaTable;
      key("athenaTable");
      out << "{\"external\":";
      value(table.external);
      key("dataColumns"); out << table.dataColumns;
      key("partitions"); out << '[';
      for (std::size_t i = 0; i < table.partitions.size(); ++i) {
        if (i) out << ',';
        const auto &partition = table.partitions[i];
        out << "{\"column\":"; value(partition.column);
        key("transform"); out << static_cast<unsigned>(partition.transform);
        if (partition.width) { key("width"); out << *partition.width; }
        key("origin"); range(partition.origin);
        out << '}';
      }
      out << ']';
      key("bucketColumns"); out << '[';
      for (std::size_t i = 0; i < table.bucketColumns.size(); ++i) {
        if (i) out << ',';
        value(table.bucketColumns[i]);
      }
      out << ']';
      if (table.bucketCount) { key("bucketCount"); out << *table.bucketCount; }
      key("rowFormat"); out << static_cast<unsigned>(table.rowFormat);
      key("serde"); value(table.serde);
      key("storageFormat"); value(table.storageFormat);
      key("inputFormat"); value(table.inputFormat);
      key("outputFormat"); value(table.outputFormat);
      key("location"); value(table.location);
      key("locationOrigin"); range(table.locationOrigin);
      const auto properties = [&](const auto &entries) {
        out << '[';
        for (std::size_t i = 0; i < entries.size(); ++i) {
          if (i) out << ',';
          const auto &entry = entries[i];
          out << "{\"name\":"; value(entry.key);
          key("value"); value(entry.value);
          key("origin"); range(entry.origin);
          key("valueOrigin"); range(entry.valueOrigin);
          out << '}';
        }
        out << ']';
      };
      key("delimiters"); properties(table.delimiters);
      key("serdeProperties"); properties(table.serdeProperties);
      key("tableProperties"); properties(table.tableProperties);
      key("origin"); range(table.origin);
      out << '}';
    }
    if (d.trino) {
      const auto &native = *d.trino;
      key("trino");
      out << '{';
      out << "\"properties\":";
      const auto properties = [&](const auto &entries) {
        out << '[';
        bool comma = false;
        for (const auto &entry : entries) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":";
          value(entry.name);
          key("value");
          out << entry.value;
          key("origin");
          range(entry.origin);
          out << '}';
        }
        out << ']';
      };
      properties(native.properties);
      key("columnProperties");
      out << '[';
      bool comma = false;
      for (const auto &entry : native.columnProperties) {
        if (comma) out << ',';
        comma = true;
        out << "{\"columnIndex\":" << entry.first;
        key("properties");
        properties(entry.second);
        out << '}';
      }
      out << ']';
      key("likes");
      out << '[';
      comma = false;
      for (const auto &like : native.likes) {
        if (comma) out << ',';
        comma = true;
        out << "{\"table\":";
        list(like.table);
        key("beforeColumn");
        out << like.beforeColumn;
        if (like.including) {
          key("includingProperties");
          value(*like.including);
        }
        key("origin");
        range(like.origin);
        out << '}';
      }
      out << ']';
      if (native.withData) {
        key("withData");
        value(*native.withData);
      }
      if (native.authorization) {
        key("authorization");
        out << "{\"kind\":" << int(native.authorization->kind);
        key("name");
        value(native.authorization->name);
        out << '}';
      }
      if (native.viewSecurity) {
        key("viewSecurity");
        value(std::string(*native.viewSecurity == TrinoViewSecurity::Invoker ? "INVOKER" : "DEFINER"));
      }
      if (native.gracePeriod) {
        key("gracePeriod");
        out << native.gracePeriod;
      }
      if (native.whenStale) {
        key("whenStale");
        value(std::string(*native.whenStale == TrinoStaleViewAction::Inline ? "INLINE" : "FAIL"));
      }
      out << '}';
    }
    if (d.redshiftLayout) {
      const auto &layout = *d.redshiftLayout;
      key("redshiftLayout");
      out << "{\"range\":";
      range(layout.origin);
      if (layout.distribution) {
        key("distribution");
        switch (*layout.distribution) {
        case RedshiftDistribution::Auto: value(std::string("AUTO")); break;
        case RedshiftDistribution::Even: value(std::string("EVEN")); break;
        case RedshiftDistribution::Key: value(std::string("KEY")); break;
        case RedshiftDistribution::All: value(std::string("ALL")); break;
        }
      }
      if (layout.distributionKey) { key("distributionKey"); value(*layout.distributionKey); }
      if (layout.sortStyle) {
        key("sortStyle");
        switch (*layout.sortStyle) {
        case RedshiftSortStyle::Auto: value(std::string("AUTO")); break;
        case RedshiftSortStyle::Compound: value(std::string("COMPOUND")); break;
        case RedshiftSortStyle::Interleaved: value(std::string("INTERLEAVED")); break;
        }
        key("sortKeys");
        list(layout.sortKeys);
      }
      if (layout.backup) { key("backup"); out << (*layout.backup ? "true" : "false"); }
      key("automaticEncoding");
      out << (layout.automaticEncoding ? "true" : "false") << '}';
    }
    if (d.spannerInterleave) {
      const auto &interleave = *d.spannerInterleave;
      key("spannerInterleave");
      out << "{\"parent\":";
      list(interleave.parent);
      key("enforceParent");
      out << (interleave.enforceParent ? "true" : "false");
      if (interleave.onDelete) {
        key("onDelete");
        value(std::string(*interleave.onDelete == ReferenceAction::Cascade ? "CASCADE" : "NO ACTION"));
      }
      key("range");
      range(interleave.origin);
      out << '}';
    }
    if (d.spannerIndexInterleave) {
      key("spannerIndexInterleave"); out << "{\"parent\":";
      list(d.spannerIndexInterleave->parent);
      key("range"); range(d.spannerIndexInterleave->origin);
      out << '}';
    }
    if (d.spannerViewSecurity) {
      const auto &security = *d.spannerViewSecurity;
      key("spannerViewSecurity"); out << "{\"mode\":";
      value(std::string(security.mode == SpannerViewSecurityMode::Invoker ? "INVOKER" : "DEFINER"));
      key("explicitClause"); out << (security.explicitClause ? "true" : "false");
      if (security.postgresInvokerOption) {
        key("postgresInvokerOption"); out << (*security.postgresInvokerOption ? "true" : "false");
      }
      key("range"); range(security.origin);
      out << '}';
    }
    if (d.spannerTtl) {
      const auto &ttl = *d.spannerTtl;
      key("spannerTtl"); out << "{\"action\":";
      constexpr const char *actions[]{"create", "add", "alter", "drop"};
      value(std::string(actions[static_cast<std::size_t>(ttl.action)]));
      if (ttl.column) {
        key("column"); value(*ttl.column);
        key("interval"); value(ttl.interval);
        key("days"); if (ttl.days) out << *ttl.days; else out << "null";
        key("columnOrigin"); range(ttl.columnOrigin);
        key("intervalOrigin"); range(ttl.intervalOrigin);
      }
      key("range"); range(ttl.origin);
      out << '}';
    }
    if (d.tdengineSuperTable) {
      key("tdengineSuperTable");
      out << "true";
      key("tdengineTags");
      out << '[';
      for (std::size_t i = 0; i < d.tdengineTags.size(); ++i) {
        if (i) out << ',';
        column(d.tdengineTags[i]);
      }
      out << ']';
    }
    if (d.tdengineSubtable) {
      const auto &child = *d.tdengineSubtable;
      key("tdengineSubtable");
      out << "{\"range\":";
      range(child.origin);
      key("tagColumns");
      out << '[';
      for (std::size_t i = 0; i < child.columns.size(); ++i) {
        if (i) out << ',';
        value(child.columns[i]);
      }
      out << ']';
      key("tagValues");
      out << '[';
      for (std::size_t i = 0; i < child.values.size(); ++i) {
        if (i) out << ',';
        out << child.values[i];
      }
      out << "]}";
    }
    if (d.iotDbTtl) {
      key("iotDbTtl");
      out << "{\"range\":";
      range(d.iotDbTtl->origin);
      if (d.iotDbTtl->kind == IoTDbTtlKind::Default)
        out << ",\"default\":true";
      else
        out << ",\"milliseconds\":" << d.iotDbTtl->milliseconds;
      out << '}';
    }
    if (d.questDbTable) {
      const auto &layout = *d.questDbTable;
      key("questDbTable");
      out << '{';
      if (layout.timestamp) {
        out << "\"timestamp\":";
        value(*layout.timestamp);
      }
      if (layout.partition) {
        if (layout.timestamp) out << ',';
        const char *unit = "";
        switch (*layout.partition) {
        case QuestDbPartition::None: unit = "NONE"; break;
        case QuestDbPartition::Hour: unit = "HOUR"; break;
        case QuestDbPartition::Day: unit = "DAY"; break;
        case QuestDbPartition::Week: unit = "WEEK"; break;
        case QuestDbPartition::Month: unit = "MONTH"; break;
        case QuestDbPartition::Year: unit = "YEAR"; break;
        }
        out << "\"partition\":";
        value(std::string(unit));
        key("partitionRange");
        range(layout.partitionRange);
      }
      out << '}';
    }
    if (!d.cnosDbDatabaseOptions.empty()) {
      key("cnosDbDatabaseOptions");
      out << '[';
      bool comma = false;
      for (const auto &option : d.cnosDbDatabaseOptions) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":";
        value(std::string(cnosDbDatabaseOptionName(option.kind)));
        key("spelling"); value(option.spelling);
        key("range"); range(option.origin);
        key("valueRange"); range(option.valueOrigin);
        if (const auto *duration = std::get_if<CnosDbDuration>(&option.value)) {
          key("unlimited"); value(duration->unlimited);
          key("seconds"); out << duration->seconds;
          key("nanoseconds"); out << duration->nanoseconds;
        } else if (const auto *number = std::get_if<std::uint64_t>(&option.value)) {
          key("number"); out << *number;
        } else if (const auto *precision = std::get_if<CnosDbPrecision>(&option.value)) {
          key("fractionalDigits"); out << static_cast<int>(*precision);
        } else if (const auto *flag = std::get_if<bool>(&option.value)) {
          key("enabled"); value(*flag);
        }
        out << '}';
      }
      out << ']';
    }
    if (!d.cnosDbTags.empty()) {
      key("cnosDbTags");
      out << '[';
      for (std::size_t i = 0; i < d.cnosDbTags.size(); ++i) {
        if (i) out << ',';
        value(d.cnosDbTags[i]);
      }
      out << ']';
    }
    if (d.informixNoLog) {
      key("informixNoLog");
      range(*d.informixNoLog);
    }
    if (d.teradataCtas) {
      const auto &ctas = *d.teradataCtas;
      const auto statistics = ctas.statistics == TeradataCtasStatistics::Copy ? "copy" :
          ctas.statistics == TeradataCtasStatistics::EmptyHistograms ? "empty-histograms" :
          ctas.statistics == TeradataCtasStatistics::Omit ? "omit" : "default";
      key("teradataCtas");
      out << "{\"source\":";
      value(std::string(ctas.tableSource ? "table" : "query"));
      key("statistics"); value(std::string(statistics));
      key("range"); range(ctas.origin);
      key("sourceRange"); range(ctas.sourceOrigin);
      key("dataRange"); range(ctas.dataOrigin);
      if (ctas.statisticsOrigin.end) {
        key("statisticsRange");
        range(ctas.statisticsOrigin);
      }
      out << '}';
    }
    if (d.teradataMultiset) {
      key("teradataMultiset");
      out << (*d.teradataMultiset ? "true" : "false");
    }
    if (d.transwarpLayout) {
      const auto &layout = *d.transwarpLayout;
      key("transwarpLayout");
      out << "{\"format\":";
      value(layout.format);
      key("external");
      value(layout.external);
      key("location");
      value(layout.location);
      key("range");
      range(layout.origin);
      if (layout.bucketCount) {
        key("bucketCount");
        out << *layout.bucketCount;
      }
      const auto list = [&](const char *label, const auto &nodes, auto write) {
        key(label);
        out << '[';
        bool first = true;
        for (const auto &node : nodes) {
          if (!first) out << ',';
          first = false;
          write(node);
        }
        out << ']';
      };
      list("bucketColumns", layout.bucketColumns, [&](const auto &entry) { value(entry); });
      list("rowKey", layout.rowKey, [&](const auto &entry) { value(entry); });
      list("partitionColumns", layout.partitionColumns, [&](const auto &entry) { column(entry); });
      list("order", layout.order, [&](const auto &entry) {
        out << "{\"column\":";
        value(entry.column);
        key("descending");
        value(entry.descending);
        key("range");
        range(entry.origin);
        out << '}';
      });
      list("properties", layout.properties, [&](const auto &entry) {
        out << "{\"name\":";
        value(entry.name);
        key("value");
        value(entry.value);
        key("range");
        range(entry.origin);
        out << '}';
      });
      out << '}';
    }
    if (d.transwarpSecondaryIndex) {
      key("transwarpSecondaryIndex");
      out << "{\"column\":";
      value(d.transwarpSecondaryIndex->column);
      key("add");
      value(d.transwarpSecondaryIndex->add);
      key("range");
      range(d.transwarpSecondaryIndex->origin);
      out << '}';
    }
    if (d.cqlIndex) {
      const auto &index = *d.cqlIndex;
      constexpr const char *implementations[]{"default", "local-table", "storage-attached", "custom"};
      constexpr const char *selectors[]{"column", "keys", "values", "entries", "full"};
      key("cqlIndex");
      out << "{\"range\":";
      range(index.origin);
      key("implementation"); value(std::string(implementations[static_cast<std::size_t>(index.implementation)]));
      key("custom"); value(index.custom);
      if (index.className) { key("class"); value(*index.className); }
      key("localPartition"); list(index.localPartition);
      key("targets");
      out << '[';
      bool comma = false;
      for (const auto &target : index.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":";
        value(target.column);
        key("selector"); value(std::string(selectors[static_cast<std::size_t>(target.selector)]));
        key("range"); range(target.origin);
        out << '}';
      }
      out << ']';
      if (index.optionsSpecified) { key("options"); cqlOptions(index.options); }
      out << '}';
    }
    if (d.couchbaseIndex) {
      const auto &index = *d.couchbaseIndex;
      constexpr const char *actions[]{"create", "build", "drop"};
      key("couchbaseIndex");
      out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(index.action)]));
      key("engine"); value(std::string(index.engine == CouchbaseIndexEngine::Fts ? "fts" : "gsi"));
      if (index.engine != CouchbaseIndexEngine::ImplicitGsi) { key("explicitUsing"); value(true); }
      if (index.primary) { key("primary"); value(true); }
      if (index.legacyDropTarget) { key("legacyDropTarget"); value(true); }
      if (index.nameSpace) { key("namespace"); value(*index.nameSpace); }
      if (index.guard != CouchbaseExistencePlacement::None) {
        key("existenceGuard");
        value(std::string(index.guard == CouchbaseExistencePlacement::Prefix ? "prefix" : "suffix"));
      }
      if (!index.includeMissing.empty()) {
        key("includeMissing");
        out << '[';
        bool first = true;
        for (const auto &[position, origin] : index.includeMissing) {
          if (!first) out << ',';
          first = false;
          out << "{\"key\":";
          value(position);
          key("range"); range(origin);
          out << '}';
        }
        out << ']';
      }
      if (index.options) { key("options"); value(index.options); }
      if (!index.hashPartitionKeys.empty()) {
        key("hashPartitionKeys");
        out << '[';
        bool first = true;
        for (const auto part : index.hashPartitionKeys) {
          if (!first) out << ',';
          first = false;
          value(part);
        }
        out << ']';
      }
      if (!index.build.empty()) {
        key("build");
        out << '[';
        bool first = true;
        for (const auto &entry : index.build) {
          if (!first) out << ',';
          first = false;
          out << '{';
          if (const auto *expression = std::get_if<ExprId>(&entry.value)) {
            out << "\"expression\":";
            value(*expression);
          } else {
            out << "\"name\":";
            value(std::get<N>(entry.value));
          }
          key("range"); range(entry.origin);
          out << '}';
        }
        out << ']';
      }
      key("range"); range(index.origin);
      out << '}';
    }
    if (d.couchbaseNamespace) {
      const auto &spec = *d.couchbaseNamespace;
      key("couchbaseNamespace");
      out << "{\"object\":";
      value(std::string(spec.object == CouchbaseNamespaceObject::Scope ? "scope" : "collection"));
      if (spec.nameSpace) { key("namespace"); value(*spec.nameSpace); }
      if (spec.guard != CouchbaseExistencePlacement::None) {
        key("existenceGuard");
        value(std::string(spec.guard == CouchbaseExistencePlacement::Prefix ? "prefix" : "suffix"));
      }
      if (spec.options) { key("options"); value(spec.options); }
      key("nameRange"); range(spec.nameOrigin);
      key("range"); range(spec.origin);
      out << '}';
    }
    if (d.cqlKeyspace) {
      const auto &spec = *d.cqlKeyspace;
      key("cqlKeyspace");
      out << "{\"range\":";
      range(spec.origin);
      if (spec.durableWrites) { key("durableWrites"); value(*spec.durableWrites); }
      if (spec.replication) {
        const auto &policy = *spec.replication;
        constexpr const char *strategies[]{"default", "simple", "network-topology", "local", "custom"};
        key("replication");
        out << "{\"strategy\":";
        value(std::string(strategies[static_cast<std::size_t>(policy.strategy)]));
        if (policy.className) { key("class"); value(*policy.className); }
        key("range"); range(policy.origin);
        key("options"); cqlOptions(policy.options);
        out << '}';
      }
      if (spec.tablets) {
        key("tablets");
        out << "{\"range\":";
        range(spec.tablets->origin);
        if (spec.tablets->enabled) { key("enabled"); value(*spec.tablets->enabled); }
        if (spec.tablets->initial) { key("initial"); out << *spec.tablets->initial; }
        out << '}';
      }
      out << '}';
    }
    if (d.cqlLayout) {
      const auto &layout = *d.cqlLayout;
      key("cqlLayout");
      out << "{\"clusteringOrder\":[";
      for (std::size_t i = 0; i < layout.clusteringOrder.size(); ++i) {
        if (i) out << ',';
        const auto &column = layout.clusteringOrder[i];
        out << "{\"column\":";
        value(column.name);
        key("descending");
        value(column.descending);
        out << '}';
      }
      out << ']';
      if (layout.defaultTtl) {
        key("defaultTtl");
        out << *layout.defaultTtl;
      }
      out << '}';
    }
    if (d.flinkLayout) {
      const auto &layout = *d.flinkLayout;
      key("flinkLayout");
      out << "{\"partitionColumns\":";
      list(layout.partitionColumns);
      if (layout.watermark) {
        key("watermark");
        out << "{\"column\":";
        value(layout.watermark->column);
        key("expression");
        out << layout.watermark->expression;
        out << '}';
      }
      key("options");
      out << '[';
      bool first = true;
      for (const auto &option : layout.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"key\":";
        value(option.key);
        key("value");
        value(option.value);
        out << '}';
      }
      out << "]}";
    }
    if (d.vastbaseLayout) {
      const auto &layout = *d.vastbaseLayout;
      key("vastbaseLayout");
      out << "{\"clusterKey\":";
      list(layout.clusterKey);
      if (layout.orientation) {
        key("orientation");
        value(std::string(*layout.orientation == TableStorageOrientation::Column ? "COLUMN" : "ROW"));
      }
      if (layout.compressed) {
        key("compressed");
        value(*layout.compressed);
      }
      key("parameters");
      out << '[';
      bool first = true;
      for (const auto &parameter : layout.parameters) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(parameter.name);
        key("kind");
        out << static_cast<int>(parameter.kind);
        key("value");
        value(parameter.value);
        key("range");
        range(parameter.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.sunDbLayout) {
      constexpr std::string_view placements[]{"CLONED", "HASH", "RANGE", "LIST", "REBALANCE"};
      constexpr std::string_view boundaries[]{"VALUES", "MAXVALUE", "DEFAULT"};
      const auto &layout = *d.sunDbLayout;
      key("sunDbLayout");
      out << "{\"placement\":";
      value(std::string(placements[static_cast<unsigned>(layout.placement)]));
      key("keys");
      list(layout.keys);
      key("clusterWide");
      value(layout.clusterWide);
      key("groups");
      list(layout.groups);
      if (layout.count) {
        key("count");
        out << *layout.count;
      }
      key("shards");
      out << '[';
      bool first = true;
      for (const auto &shard : layout.shards) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(shard.name);
        if (shard.group) {
          key("group");
          value(*shard.group);
        }
        key("boundary");
        value(std::string(boundaries[static_cast<unsigned>(shard.boundary)]));
        key("values");
        out << '[';
        for (std::size_t i = 0; i < shard.values.size(); ++i) {
          if (i) out << ',';
          out << shard.values[i];
        }
        out << ']';
        key("range");
        range(shard.origin);
        out << '}';
      }
      out << ']';
      key("range");
      range(layout.origin);
      out << '}';
    }
    if (d.goldenDistribution) {
      const auto &distribution = *d.goldenDistribution;
      key("goldenDistribution");
      out << "{\"method\":";
      value(std::string(distribution.range ? "RANGE" : "HASH"));
      key("keys");
      out << '[';
      for (std::size_t i = 0; i < distribution.keys.size(); ++i) {
        if (i) out << ',';
        value(distribution.keys[i]);
      }
      out << ']';
      key("shards");
      out << '[';
      bool first = true;
      for (const auto &shard : distribution.shards) {
        if (!first) out << ',';
        first = false;
        out << "{\"group\":";
        value(shard.group);
        key("maximum");
        value(shard.maximum);
        key("bound");
        out << '[';
        for (std::size_t i = 0; i < shard.bound.size(); ++i) {
          if (i) out << ',';
          out << shard.bound[i];
        }
        out << ']';
        key("range");
        range(shard.origin);
        out << '}';
      }
      out << ']';
      key("range");
      range(distribution.origin);
      out << '}';
    }
    if (!d.manticoreTableOptions.empty()) {
      key("manticoreTableOptions");
      out << '[';
      bool first = true;
      for (const auto &option : d.manticoreTableOptions) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(option.name);
        key("value");
        value(option.value);
        key("range");
        range(option.origin);
        out << '}';
      }
      out << ']';
    }
    if (d.xuguPartitions) {
      const auto write = [&](const auto &level) {
        out << "{\"method\":";
        value(std::string(level.method == PartitionMethod::Hash ? "HASH" :
                          level.method == PartitionMethod::Range ? "RANGE" : "LIST"));
        key("range");
        range(level.origin);
        key("keys");
        out << '[';
        bool first = true;
        for (const auto &column : level.keys) {
          if (!first) out << ',';
          first = false;
          value(column);
        }
        out << ']';
        if (level.count) {
          key("count");
          out << *level.count;
        }
        if (level.interval) {
          key("interval");
          out << "{\"amount\":" << level.interval->amount;
          key("unit");
          value(std::string(intervalUnitName(level.interval->unit)));
          out << '}';
        }
        key("entries");
        out << '[';
        first = true;
        for (const auto &entry : level.entries) {
          if (!first) out << ',';
          first = false;
          out << "{\"name\":";
          value(entry.name);
          constexpr const char *boundaries[]{"VALUES", "MAXVALUES", "OTHERVALUES"};
          key("boundary");
          value(std::string(boundaries[static_cast<std::size_t>(entry.boundary)]));
          key("range");
          range(entry.origin);
          key("values");
          out << '[';
          for (std::size_t i = 0; i < entry.values.size(); ++i) {
            if (i) out << ',';
            out << entry.values[i];
          }
          out << "]}";
        }
        out << "]}";
      };
      key("xuguPartitions");
      out << "{\"primary\":";
      write(d.xuguPartitions->primary);
      if (d.xuguPartitions->secondary) {
        key("secondary");
        write(*d.xuguPartitions->secondary);
      }
      out << '}';
    }
    if (d.mppStorage) {
      const auto &storage = *d.mppStorage;
      key("mppStorage");
      out << "{\"range\":";
      range(storage.origin);
      key("accessMethod");
      list(storage.accessMethod);
      if (storage.orientation) {
        key("orientation");
        value(std::string(*storage.orientation == MppStorageOrientation::Row ? "row" : "column"));
      }
      if (storage.appendOptimized) { key("appendOptimized"); value(*storage.appendOptimized); }
      if (storage.checksum) { key("checksum"); value(*storage.checksum); }
      if (storage.encoding) { key("encoding"); mppEncoding(*storage.encoding); }
      if (!storage.relOptions.empty()) { key("options"); indexOptions(storage.relOptions); }
      key("columnEncodings");
      out << '[';
      bool comma = false;
      for (const auto &column : storage.columnEncodings) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":";
        value(column.column);
        key("encoding"); mppEncoding(column.encoding);
        out << '}';
      }
      out << "]}";
    }
    if (d.gbase8cStorage) {
      const auto &storage = *d.gbase8cStorage;
      key("gbase8cStorage");
      out << "{\"range\":";
      range(storage.origin);
      if (storage.orientation) {
        key("orientation");
        value(std::string(*storage.orientation == GBase8cOrientation::Row ? "ROW" : "COLUMN"));
      }
      if (storage.fillFactor) {
        key("fillFactor");
        out << *storage.fillFactor;
      }
      if (storage.compressed) {
        key("compressed");
        value(*storage.compressed);
      }
      out << '}';
    }
    if (d.iotDbTree) {
      const auto &tree = *d.iotDbTree;
      key("iotDbTree");
      out << "{\"aligned\":";
      value(tree.aligned);
      key("measurements");
      out << '[';
      bool first = true;
      for (const auto &measurement : tree.measurements) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(measurement.name);
        key("alias");
        value(measurement.alias);
        key("type");
        value(measurement.type);
        key("encoding");
        value(measurement.encoding);
        key("compressor");
        value(measurement.compressor);
        const auto properties = [&](const char *label, const auto &entries) {
          key(label);
          out << '[';
          bool firstProperty = true;
          for (const auto &entry : entries) {
            if (!firstProperty) out << ',';
            firstProperty = false;
            out << "{\"key\":";
            value(entry.first);
            key("value");
            value(entry.second);
            out << '}';
          }
          out << ']';
        };
        properties("tags", measurement.tags);
        properties("attributes", measurement.attributes);
        key("range");
        range(measurement.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.gbase8sLayout) {
      const auto &layout = *d.gbase8sLayout;
      key("gbase8sLayout");
      out << "{\"dbspace\":";
      value(layout.dbspace);
      if (layout.tableKind) {
        key("tableKind");
        value(std::string(*layout.tableKind == GBase8sTableKind::Raw ? "RAW" : "STANDARD"));
      }
      if (layout.logging) {
        constexpr const char *modes[]{"UNBUFFERED", "BUFFERED", "ANSI"};
        key("logging");
        value(std::string(modes[static_cast<std::size_t>(*layout.logging)]));
      }
      if (layout.nlsCaseInsensitive) {
        key("nlsCaseInsensitive");
        value(*layout.nlsCaseInsensitive);
      }
      if (layout.lockMode) {
        key("lockMode");
        value(std::string(*layout.lockMode == GBase8sLockMode::Row ? "ROW" : "PAGE"));
      }
      if (layout.fragmentation) {
        const auto &fragments = *layout.fragmentation;
        key("fragmentation");
        out << "{\"strategy\":";
        value(std::string(fragments.roundRobin ? "ROUND ROBIN" : "EXPRESSION"));
        key("range");
        range(fragments.origin);
        key("entries");
        out << '[';
        bool first = true;
        for (const auto &entry : fragments.entries) {
          if (!first) out << ',';
          first = false;
          out << "{\"name\":";
          value(entry.name);
          key("dbspace");
          value(entry.dbspace);
          key("remainder");
          value(entry.remainder);
          key("predicate");
          out << entry.predicate;
          key("range");
          range(entry.origin);
          out << '}';
        }
        out << "]}";
      }
      out << '}';
    }
    if (d.sharding) {
      const auto &sharding = *d.sharding;
      constexpr const char *placements[]{"DEFAULT", "HASH", "BROADCAST", "SINGLE", "SHARD"};
      key("sharding");
      out << "{\"placement\":";
      value(std::string(placements[static_cast<std::size_t>(sharding.placement)]));
      key("key");
      value(sharding.key);
      key("group");
      value(sharding.group);
      key("range");
      range(sharding.origin);
      out << '}';
    }
    if (d.drdsLayout) {
      key("drdsLayout");
      drdsLayout(*d.drdsLayout);
    }
    if (d.fireboltTable) {
      const auto &layout = *d.fireboltTable;
      key("fireboltTable"); out << "{\"kind\":";
      value(std::string(layout.kind == FireboltTableKind::Dimension ? "dimension" : "fact"));
      if (layout.kindOrigin) { key("kindRange"); range(*layout.kindOrigin); }
      if (layout.clone) { key("clone"); value(true); }
      if (layout.primaryOrigin) {
        constexpr const char *actions[]{"none", "define", "replace", "drop"};
        key("primaryIndexAction"); value(std::string(actions[static_cast<std::size_t>(layout.primaryIndexAction)]));
        key("primaryIndex"); list(layout.primaryIndex);
        key("primaryRange"); range(*layout.primaryOrigin);
      }
      if (layout.partitionOrigin) {
        key("partitionExpressions"); out << '[';
        bool comma = false;
        for (const auto expression : layout.partitions) {
          if (comma) out << ',';
          comma = true;
          out << expression;
        }
        out << ']';
        key("partitionRange"); range(*layout.partitionOrigin);
      }
      if (layout.optionsOrigin) {
        key("options"); out << '[';
        bool comma = false;
        for (const auto &option : layout.options) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":"; value(option.name);
          key("expression"); out << option.expression;
          key("range"); range(option.origin);
          out << '}';
        }
        out << ']';
        key("optionsRange"); range(*layout.optionsOrigin);
      }
      out << '}';
    }
    if (d.synapseTable) {
      const auto &layout = *d.synapseTable;
      constexpr const char *distributions[]{"default", "round-robin", "hash", "replicate"};
      constexpr const char *storage[]{"default", "heap", "clustered-index", "columnstore"};
      key("synapseTable"); out << "{\"distribution\":";
      value(std::string(distributions[static_cast<std::size_t>(layout.distribution)]));
      key("distributionKeys"); list(layout.distributionKeys);
      key("storage"); value(std::string(storage[static_cast<std::size_t>(layout.storage)]));
      if (layout.maxDop) { key("maxDop"); out << *layout.maxDop; }
      if (layout.maxDopOrigin) { key("maxDopRange"); range(*layout.maxDopOrigin); }
      if (!layout.indexKeys.empty()) {
        key("indexKeys"); out << '[';
        bool comma = false;
        for (const auto &index : layout.indexKeys) {
          if (comma) out << ',';
          comma = true;
          out << "{\"column\":"; value(index.column);
          if (index.descending) { key("descending"); value(*index.descending); }
          key("range"); range(index.origin);
          out << '}';
        }
        out << ']';
      }
      if (layout.partition) {
        key("partition"); out << "{\"column\":"; value(layout.partition->column);
        key("right"); value(layout.partition->right);
        key("boundaries"); out << '[';
        bool comma = false;
        for (const auto bound : layout.partition->boundaries) {
          if (comma) out << ',';
          comma = true;
          out << bound;
        }
        out << ']';
        key("range"); range(layout.partition->origin);
        out << '}';
      }
      key("range"); range(layout.origin);
      out << '}';
    }
    if (const auto &rowIds = d.edbTableRowIds) {
      key("edbTableRowIds");
      out << "{\"enabled\":" << (rowIds->enabled ? "true" : "false");
      if (rowIds->origin) {
        out << ",\"range\":";
        range(*rowIds->origin);
      }
      out << '}';
    }
    if (d.snowflakeClone) {
      const auto &clone = *d.snowflakeClone;
      key("snowflakeClone"); out << "{\"source\":";
      list(clone.source);
      if (clone.snapshot) {
        constexpr const char *kinds[]{"timestamp", "offset", "statement"};
        const auto &point = *clone.snapshot;
        out << ",\"snapshot\":{\"kind\":";
        value(std::string(kinds[static_cast<std::size_t>(point.kind)]));
        key("value"); out << point.value;
        key("before"); value(point.before);
        key("range"); range(point.origin);
        out << '}';
      }
      if (clone.ignoreRetention) { key("ignoreRetention"); value(true); }
      if (clone.ignoreHybridTables) { key("ignoreHybridTables"); value(true); }
      if (clone.includeInternalStages) { key("includeInternalStages"); value(true); }
      if (clone.copyGrants) { key("copyGrants"); value(true); }
      if (clone.copyTags) { key("copyTags"); value(true); }
      if (clone.copyComments) { key("copyComments"); value(true); }
      key("range"); range(clone.origin);
      out << '}';
    }
    if (d.verticaProjection) {
      const auto &projection = *d.verticaProjection;
      constexpr const char *actions[]{"create", "drop", "rename", "enable", "disable", "set-range", "remove-range"};
      constexpr const char *kinds[]{"standard", "live-aggregate", "top-k"};
      constexpr const char *segmentations[]{"default", "hash", "unsegmented"};
      key("verticaProjection"); out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(projection.action)]));
      if (projection.action == VerticaProjectionAction::Create) {
        key("kind"); value(std::string(kinds[static_cast<std::size_t>(projection.kind)]));
        key("segmentation"); value(std::string(segmentations[static_cast<std::size_t>(projection.segmentation)]));
      }
      if (projection.rename) { key("rename"); value(*projection.rename); }
      if (projection.offset) { key("offset"); out << *projection.offset; }
      if (projection.ksafeWritten) {
        key("ksafe");
        if (projection.ksafe) out << *projection.ksafe;
        else out << "null";
      }
      if (projection.lower) { key("rangeLower"); out << projection.lower; }
      if (projection.upper) { key("rangeUpper"); out << projection.upper; }
      key("columns"); out << '[';
      for (std::size_t i = 0; i < projection.columns.size(); ++i) {
        if (i) out << ',';
        const auto &column = projection.columns[i];
        out << "{\"name\":";
        value(column.name);
        if (column.encoding) { key("encoding"); value(*column.encoding); }
        if (column.accessRank) { key("accessRank"); out << *column.accessRank; }
        if (column.storageGroup) { key("storageGroup"); out << column.storageGroup; }
        key("range"); range(column.origin);
        out << '}';
      }
      out << ']';
      key("range"); range(projection.origin);
      out << '}';
    }
    if (d.db2BusinessPeriod) {
      const auto &period = *d.db2BusinessPeriod;
      key("db2BusinessPeriod"); out << "{\"start\":";
      value(period.start);
      key("end"); value(period.end);
      key("range"); range(period.origin);
      out << '}';
    }
    if (d.snowflakeDynamicTable) {
      const auto &table = *d.snowflakeDynamicTable;
      constexpr const char *actions[] = {"define", "drop", "suspend", "resume", "refresh", "rename", "set"};
      constexpr const char *refresh[] = {"auto", "full", "incremental", "adaptive"};
      key("snowflakeDynamicTable"); out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(table.action)]));
      if (table.transient) { key("transient"); value(true); }
      if (table.copySession) { key("copySession"); value(true); }
      if (table.lag) {
        if (table.lag->seconds) { key("lagSeconds"); out << *table.lag->seconds; }
        else { key("downstream"); value(true); }
        key("lagRange"); range(table.lag->origin);
      }
      if (table.warehouse) { key("warehouse"); value(*table.warehouse); }
      if (table.initializationWarehouse) { key("initializationWarehouse"); value(*table.initializationWarehouse); }
      if (table.refresh) { key("refresh"); value(std::string(refresh[static_cast<std::size_t>(*table.refresh)])); }
      if (table.initialize) {
        key("initialize"); value(std::string(*table.initialize == SnowflakeDynamicInitialize::OnCreate
                                              ? "on-create" : "on-schedule"));
      }
      if (table.schedulerEnabled) { key("schedulerEnabled"); value(*table.schedulerEnabled); }
      if (table.retentionDays) { key("retentionDays"); out << *table.retentionDays; }
      if (table.extensionDays) { key("extensionDays"); out << *table.extensionDays; }
      if (!table.columnComments.empty()) { key("columnComments"); list(table.columnComments); }
      key("range"); range(table.origin);
      out << '}';
    }
    if (d.fabricWarehouseTable) {
      const auto &table = *d.fabricWarehouseTable;
      constexpr const char *storage[] = {"warehouse", "local-temporary", "distributed-temporary"};
      key("fabricWarehouseTable"); out << "{\"storage\":";
      value(std::string(storage[static_cast<std::size_t>(table.storage)]));
      key("clusteringColumns"); list(table.clusteringColumns);
      if (table.selectInto) { key("selectInto"); range(*table.selectInto); }
      key("range"); range(table.options);
      out << '}';
    }
    if (d.cubridSerial) { key("cubridSerial"); range(*d.cubridSerial); }
    if (d.cubridSerialOwner) { key("cubridSerialOwner"); value(*d.cubridSerialOwner); }
    if (d.voltDbTable) {
      const auto &table = *d.voltDbTable;
      key("voltDbTable"); out << "{\"range\":"; range(table.origin);
      key("stream"); value(table.stream);
      if (table.partition) { key("partition"); value(*table.partition); }
      if (table.dropTtl) { key("dropTtl"); value(true); }
      if (table.ttl) {
        const auto &ttl = *table.ttl;
        key("ttl"); out << "{\"column\":"; value(ttl.column);
        key("value"); out << ttl.value;
        key("unit"); out << int(ttl.unit);
        if (ttl.batchSize) { key("batchSize"); out << *ttl.batchSize; }
        if (ttl.maxFrequency) { key("maxFrequency"); out << *ttl.maxFrequency; }
        key("range"); range(ttl.origin); out << '}';
      }
      if (table.route) {
        const auto &route = *table.route;
        key("route"); out << "{\"target\":"; value(route.target);
        key("topic"); value(route.topic);
        key("migrate"); value(route.migrate);
        const auto columns = [&](const char *label, const auto &values) {
          key(label); out << '[';
          for (std::size_t i = 0; i < values.size(); ++i) {
            if (i) out << ',';
            value(values[i]);
          }
          out << ']';
        };
        columns("keyColumns", route.key);
        columns("valueColumns", route.value);
        key("events"); out << '[';
        bool comma = false;
        constexpr const char *events[]{"insert", "delete", "update-old", "update-new"};
        for (const auto event : route.events) {
          if (comma) out << ',';
          comma = true;
          value(std::string(events[static_cast<std::size_t>(event)]));
        }
        out << ']';
        key("range"); range(route.origin); out << '}';
      }
      out << '}';
    }
    if (d.timesTenTable) {
      const auto &table = *d.timesTenTable;
      key("timesTenTable"); out << "{\"range\":"; range(table.origin);
      if (table.hashPages) {
        key("hashColumns"); list(table.hashColumns);
        key("hashPages"); out << *table.hashPages;
      }
      if (table.distribution) {
        constexpr const char *modes[]{"hash", "reference", "duplicate"};
        key("distribution"); value(std::string(modes[static_cast<std::size_t>(*table.distribution)]));
        if (!table.distributionColumns.empty()) { key("distributionColumns"); list(table.distributionColumns); }
        if (table.foreignKey) { key("foreignKey"); value(*table.foreignKey); }
      }
      if (table.aging) {
        key("aging"); out << "{\"enabled\":"; value(table.aging->enabled);
        if (table.aging->column) { key("column"); value(*table.aging->column); }
        const auto writePeriod = [&](const char *field, const TimesTenAgingPeriod &period) {
          key(field); out << "{\"amount\":" << period.amount;
          key("unit"); value(std::string(intervalUnitName(period.unit)));
          key("range"); range(period.origin); out << '}';
        };
        if (table.aging->lifetime) writePeriod("lifetime", *table.aging->lifetime);
        if (table.aging->cycle) writePeriod("cycle", *table.aging->cycle);
        out << '}';
      }
      out << '}';
    }
    if (d.netezzaTable) {
      const auto &table = *d.netezzaTable;
      key("netezzaTable"); out << "{\"range\":"; range(table.origin);
      if (table.backup) {
        constexpr const char *options[]{"on", "off", "data-off"};
        key("backup"); value(std::string(options[static_cast<std::size_t>(*table.backup)]));
      }
      if (table.storage) {
        key("storage"); value(std::string(*table.storage == NetezzaStorage::Block ? "block" : "object"));
      }
      if (table.retentionDays) { key("retentionDays"); out << *table.retentionDays; }
      key("organizeNone"); value(table.organizeNone);
      key("rowSecurity"); value(table.rowSecurity);
      out << '}';
    }
    if (d.alloyDbScann) {
      const auto &index = *d.alloyDbScann;
      const auto &putInteger = [&](const char *name, const std::optional<std::uint64_t> &n) {
        if (n) { key(name); out << *n; }
      };
      key("alloyDbScann"); out << "{\"range\":"; range(index.origin);
      if (index.distance) {
        constexpr const char *names[]{"l2", "dot_product", "cosine"};
        key("distance"); value(std::string(names[static_cast<std::size_t>(*index.distance)]));
      }
      if (index.mode) { key("mode"); value(std::string(*index.mode == AlloyDbScannMode::Auto ? "auto" : "manual")); }
      if (index.quantizer) {
        constexpr const char *names[]{"flat", "sq8", "ah"};
        key("quantizer"); value(std::string(names[static_cast<std::size_t>(*index.quantizer)]));
      }
      if (index.optimization) {
        key("optimization");
        value(std::string(*index.optimization == AlloyDbScannOptimization::Balanced ? "balanced" : "search-optimized"));
      }
      putInteger("dimensions", index.dimensions);
      putInteger("leaves", index.leaves);
      putInteger("levels", index.levels);
      if (index.pca) { key("pca"); value(*index.pca); }
      if (index.autoMaintenance) { key("autoMaintenance"); value(*index.autoMaintenance); }
      out << '}';
    }
    if (d.ksqlSource) {
      const auto &source = *d.ksqlSource;
      key("ksqlSource"); out << "{\"kind\":";
      value(std::string(source.kind == KsqlSourceKind::Stream ? "stream" : "table"));
      key("readOnly"); value(source.readOnly);
      key("deleteTopic"); value(source.deleteTopic);
      key("properties"); out << '[';
      bool comma = false;
      for (const auto &property : source.properties) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":"; value(property.name);
        key("value"); value(property.value);
        key("valueKind"); out << int(property.valueKind);
        key("range"); range(property.origin);
        out << '}';
      }
      out << ']';
      key("range"); range(source.origin);
      out << '}';
    }
    if (d.sqlAnywhereTemporaryTable) {
      const auto &table = *d.sqlAnywhereTemporaryTable;
      constexpr const char *scopes[]{"global", "local", "declared-local", "hash-local"};
      constexpr const char *policies[]{"delete", "preserve", "non-transactional"};
      key("sqlAnywhereTemporaryTable");
      out << "{\"scope\":"; value(std::string(scopes[static_cast<std::size_t>(table.scope)]));
      key("commitRows"); value(std::string(policies[static_cast<std::size_t>(table.commitRows())]));
      key("explicitCommitPolicy"); value(table.writtenCommit.has_value());
      key("shared"); value(table.shared);
      key("range"); range(table.origin);
      out << '}';
    }
    if (d.pinotTable) {
      const auto &table = *d.pinotTable;
      key("pinotTable"); out << "{\"externalOptions\":";
      value(table.externalOptions);
      if (table.type) {
        key("type"); value(std::string(*table.type == PinotTableType::Offline ? "OFFLINE" : "REALTIME"));
      }
      key("properties"); out << '[';
      bool comma = false;
      for (const auto &property : table.properties) {
        if (comma) out << ',';
        comma = true;
        out << "{\"key\":"; value(property.key);
        key("value"); value(property.value);
        key("range"); range(property.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.drillTable) {
      key("drillTable"); out << "{\"partitionColumns\":";
      list(d.drillTable->partitions);
      out << '}';
    }
    if (d.crateTable) {
      const auto &table = *d.crateTable;
      key("crateTable"); out << "{\"partitions\":";
      list(table.partitions);
      if (table.routing) { key("routing"); value(*table.routing); }
      if (table.shards) { key("shards"); out << *table.shards; }
      if (table.clusterOrigin) { key("clusterRange"); range(*table.clusterOrigin); }
      if (table.settingsOrigin) { key("settingsRange"); range(*table.settingsOrigin); }
      if (!table.fullTextIndexes.empty()) { key("fullTextIndexes"); list(table.fullTextIndexes); }
      if (!table.settings.empty()) { key("settings"); list(table.settings); }
      out << '}';
    }
    if (d.ydbTable) {
      const auto &layout = *d.ydbTable;
      key("ydbTable"); out << "{\"partitions\":";
      list(layout.partitions);
      if (layout.storage) {
        key("storage");
        value(std::string(*layout.storage == YdbStorage::Row ? "row" : "column"));
      }
      if (layout.settingsOrigin) { key("settingsRange"); range(*layout.settingsOrigin); }
      if (!layout.settings.empty()) {
        key("settings"); out << '[';
        bool comma = false;
        for (const auto &setting : layout.settings) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":";
          value(setting.name);
          key("value"); value(setting.value);
          key("range"); range(setting.origin);
          if (setting.reset) { key("reset"); value(true); }
          if (setting.integer) { key("integer"); out << *setting.integer; }
          if (setting.enabled) { key("enabled"); value(*setting.enabled); }
          if (setting.expression) { key("expression"); out << setting.expression; }
          out << '}';
        }
        out << ']';
      }
      if (layout.ttl) {
        const auto &policy = *layout.ttl;
        key("ttl"); out << "{\"column\":";
        value(policy.column);
        key("columnRange"); range(policy.columnOrigin);
        key("range"); range(policy.origin);
        if (policy.unit) {
          constexpr const char *units[]{"seconds", "milliseconds", "microseconds", "nanoseconds"};
          key("unit"); value(std::string(units[static_cast<std::size_t>(*policy.unit)]));
        }
        key("tiers"); out << '[';
        bool comma = false;
        for (const auto &tier : policy.tiers) {
          if (comma) out << ',';
          comma = true;
          out << "{\"duration\":";
          value(tier.duration);
          if (tier.microseconds) { key("microseconds"); out << *tier.microseconds; }
          key("externalSource"); list(tier.externalSource);
          key("range"); range(tier.origin);
          out << '}';
        }
        out << "]}";
      }
      if (layout.resetTtl) { key("resetTtl"); value(true); }
      out << '}';
    }
    if (d.monetDbTable) {
      constexpr const char *kinds[]{"regular", "merge", "replica"};
      constexpr const char *strategies[]{"none", "range", "values"};
      const auto &layout = *d.monetDbTable;
      key("monetDbTable");
      out << "{\"kind\":";
      value(std::string(kinds[static_cast<std::size_t>(layout.kind)]));
      key("partitionStrategy"); value(std::string(strategies[static_cast<std::size_t>(layout.strategy)]));
      key("range"); range(layout.origin);
      if (layout.key) {
        key("key"); out << layout.key;
        key("namedColumn"); value(layout.namedColumn);
      }
      out << '}';
    }
    if (d.monetDbIndex) {
      constexpr const char *kinds[]{"declared", "imprints", "ordered"};
      const auto &index = *d.monetDbIndex;
      key("monetDbIndex");
      out << "{\"kind\":";
      value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
      key("uniqueSpelling"); value(index.uniqueSpelling);
      key("origin"); range(index.origin);
      out << '}';
    }
    if (d.monetDbTableAccess) {
      constexpr const char *modes[]{"read-write", "read-only", "insert-only"};
      key("monetDbTableAccess");
      value(std::string(modes[static_cast<std::size_t>(d.monetDbTableAccess->mode)]));
      key("monetDbTableAccessRange"); range(d.monetDbTableAccess->origin);
    }
    if (d.monetDbLink) {
      constexpr const char *actions[]{"add", "set", "drop"};
      constexpr const char *bounds[]{"none", "range", "values", "null-only"};
      const auto &link = *d.monetDbLink;
      key("monetDbLink");
      out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(link.action)]));
      key("relation"); list(link.relation);
      key("relationRange"); range(link.relationOrigin);
      key("bound"); value(std::string(bounds[static_cast<std::size_t>(link.bound)]));
      key("range"); range(link.origin);
      key("withNullValues"); value(link.withNullValues);
      if (link.lower) { key("lower"); out << link.lower; }
      if (link.upper) { key("upper"); out << link.upper; }
      if (!link.values.empty()) {
        key("values");
        out << '[';
        bool comma = false;
        for (const auto expression : link.values) {
          if (comma) out << ',';
          comma = true;
          out << expression;
        }
        out << ']';
      }
      if (link.restrict) { key("restrict"); value(true); }
      if (link.cascade) { key("cascade"); value(true); }
      out << '}';
    }
    if (d.hologresProperties) {
      key("hologresProperties");
      list(*d.hologresProperties);
    }
    if (d.singleStoreLayout) {
      const auto &layout = *d.singleStoreLayout;
      key("singleStoreLayout"); out << "{\"rowstore\":";
      value(layout.rowstore);
      key("reference"); value(layout.reference);
      key("prefix"); range(layout.prefix);
      const auto writeKey = [&](const char *label, const auto &spec) {
        if (!spec) return;
        key(label); out << "{\"name\":";
        value(spec->name);
        key("columns"); list(spec->columns);
        if (!spec->descending.empty()) {
          key("descending"); out << '[';
          bool first = true;
          for (const auto &descending : spec->descending) {
            if (!first) out << ',';
            first = false;
            if (descending) value(*descending); else out << "null";
          }
          out << ']';
        }
        if (spec->method) {
          key("method"); value(std::string(*spec->method == TableIndexMethod::Hash ? "hash" : "btree"));
        }
        key("metadataOnly"); value(spec->metadataOnly);
        key("range"); range(spec->origin);
        out << '}';
      };
      writeKey("shard", layout.shard);
      writeKey("sort", layout.sort);
      if (layout.columnGroup) {
        key("columnGroupName"); value(layout.columnGroupName);
        key("columnGroup"); range(*layout.columnGroup);
      }
      key("options"); out << '[';
      bool first = true;
      constexpr const char *options[]{"AUTOSTATS_CARDINALITY_MODE", "AUTOSTATS_HISTOGRAM_MODE",
                                      "AUTOSTATS_SAMPLING", "SQL_MODE"};
      for (const auto &option : layout.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(std::string(options[static_cast<std::size_t>(option.kind)]));
        key("value"); value(option.value);
        key("range"); range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.polarDbXPartitionPrefix) {
      key("polarDbXPartitionPrefix");
      range(*d.polarDbXPartitionPrefix);
    }
    if (d.polarDbXIndex) polarDbXIndex(*d.polarDbXIndex);
    if (d.polarDbXDatabase) {
      const auto &options = *d.polarDbXDatabase;
      key("polarDbXDatabase");
      out << "{\"mode\":";
      if (options.mode) value(std::string(*options.mode == PolarDbXDatabaseMode::Auto ? "auto" : "drds"));
      else out << "null";
      key("defaultSingle");
      if (options.defaultSingle) value(*options.defaultSingle); else out << "null";
      key("locality"); value(options.locality);
      out << '}';
    }
    if (d.yashanTable) {
      const auto &table = *d.yashanTable;
      key("yashanTable");
      out << "{\"organization\":";
      if (table.organization) {
        constexpr const char *names[]{"HEAP", "TAC", "LSC"};
        value(std::string(names[static_cast<std::size_t>(*table.organization)]));
      } else out << "null";
      key("sortColumns");
      list(table.sortColumns);
      key("sortDescending");
      value(table.sortDescending);
      key("sortNullsFirst");
      value(table.sortNullsFirst);
      key("sortScol");
      value(table.sortScol);
      key("maintenance");
      out << '[';
      for (std::size_t i = 0; i < table.maintenance.size(); ++i) {
        if (i) out << ',';
        const auto &option = table.maintenance[i];
        constexpr const char *actions[]{"TRANSFORM", "COMPACT", "BUILD AC", "MCOL"};
        out << "{\"action\":";
        value(std::string(actions[static_cast<std::size_t>(option.action)]));
        key("enable");
        value(option.enable);
        key("range");
        range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    const auto duration = [&](const char *label, const std::optional<KwDbRetention> &spec) {
      if (!spec) return;
      constexpr const char *units[]{"second", "minute", "hour", "day", "week", "month", "year"};
      key(label);
      out << "{\"amount\":" << spec->amount;
      key("unit");
      value(std::string(units[static_cast<std::size_t>(spec->unit)]));
      key("range");
      range(spec->origin);
      out << '}';
    };
    if (d.kwDbTimeSeriesDatabase) {
      const auto &database = *d.kwDbTimeSeriesDatabase;
      key("kwDbTimeSeriesDatabase");
      out << "{\"range\":";
      range(database.origin);
      duration("retention", database.retention);
      duration("partitionInterval", database.partitionInterval);
      out << '}';
    }
    if (d.kwDbTimeSeriesTable) {
      const auto &table = *d.kwDbTimeSeriesTable;
      key("kwDbTimeSeriesTable");
      out << "{\"range\":";
      range(table.origin);
      key("tags");
      out << '[';
      for (std::size_t i = 0; i < table.tags.size(); ++i) {
        if (i) out << ',';
        column(table.tags[i]);
      }
      out << ']';
      key("primaryTags");
      list(table.primaryTags);
      if (table.hashSize) {
        key("hashSize");
        out << *table.hashSize;
      }
      duration("retention", table.retention);
      out << '}';
    }
    if (d.hsqlDbTemporal) {
      const auto &temporal = *d.hsqlDbTemporal;
      constexpr const char *operations[]{"define", "add-period", "drop-period", "enable-versioning", "disable-versioning"};
      key("hsqlDbTemporal"); out << "{\"operation\":";
      value(std::string(operations[static_cast<std::size_t>(temporal.operation)]));
      key("versioned"); value(temporal.versioned);
      if (temporal.dropBehavior != DropBehavior::Default) {
        key("dropBehavior");
        value(std::string(temporal.dropBehavior == DropBehavior::Cascade ? "cascade" : "restrict"));
      }
      if (temporal.period) {
        key("period"); out << "{\"start\":";
        value(temporal.period->start);
        key("end"); value(temporal.period->end);
        key("range"); range(temporal.period->origin);
        out << '}';
      }
      key("range"); range(temporal.origin);
      out << '}';
    }
    if (d.hsqlTableStorage) {
      key("hsqlTableStorage");
      const auto storage = *d.hsqlTableStorage;
      value(std::string(storage == HsqlTableStorage::Memory ? "MEMORY" :
                        storage == HsqlTableStorage::Cached ? "CACHED" : "TEXT"));
    }
    if (d.derbyTemporaryTable) {
      key("derbyTemporaryTable");
      const auto &temporary = *d.derbyTemporaryTable;
      out << "{\"preserveRowsOnCommit\":" << (temporary.preserveRowsOnCommit.value_or(false) ? "true" : "false")
          << ",\"explicitCommit\":" << (temporary.preserveRowsOnCommit ? "true" : "false")
          << ",\"explicitRollback\":" << (temporary.explicitRollback ? "true" : "false")
          << ",\"origin\":[" << temporary.origin.begin << ',' << temporary.origin.end << "]}";
    }
    if (d.igniteIndex) {
      const auto &index = *d.igniteIndex;
      key("igniteIndex");
      out << "{\"kind\":";
      constexpr const char *kinds[]{"SORTED", "HASH", "SPATIAL"};
      value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
      if (index.inlineSize) {
        key("inlineSize"); out << *index.inlineSize;
      }
      if (index.parallel) {
        key("parallel"); out << *index.parallel;
      }
      key("origin"); range(index.origin);
      out << '}';
    }
    if (d.igniteZone) {
      const auto &zone = *d.igniteZone;
      key("igniteZone");
      out << "{\"makeDefault\":";
      value(zone.makeDefault);
      key("legacySyntax"); value(zone.legacySyntax);
      key("renameTo"); value(zone.renameTo);
      key("origin"); range(zone.origin);
      key("storageProfiles"); out << '[';
      bool first = true;
      for (const auto &profile : zone.storageProfiles) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":"; value(profile.name);
        key("origin"); range(profile.origin);
        out << '}';
      }
      out << ']';
      key("options"); out << '[';
      first = true;
      for (const auto &option : zone.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"kind\":"; value(std::string(igniteZoneParameterName(option.kind)));
        key("value");
        if (const auto *n = std::get_if<std::int64_t>(&option.value)) out << *n;
        else if (const auto *text = std::get_if<std::string>(&option.value)) value(*text);
        else value(std::string(std::get<IgniteZoneKeywordValue>(option.value) == IgniteZoneKeywordValue::All ? "ALL" : "OFF"));
        key("origin"); range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.igniteTable) {
      const auto &table = *d.igniteTable;
      key("igniteTable");
      out << "{\"zone\":";
      value(table.zone);
      key("storageProfile");
      value(table.storageProfile);
      key("colocation");
      list(table.colocation);
      key("cacheOptions");
      out << '[';
      for (std::size_t i = 0; i < table.cacheOptions.size(); ++i) {
        if (i) out << ',';
        const auto &option = table.cacheOptions[i];
        out << "{\"name\":";
        value(option.name);
        key("value");
        value(option.value);
        key("range");
        range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.risingWaveWatermark) {
      const auto &watermark = *d.risingWaveWatermark;
      key("risingWaveWatermark");
      out << "{\"column\":";
      value(watermark.column);
      key("expression");
      out << watermark.expression;
      key("withTtl");
      value(watermark.withTtl);
      key("range");
      range(watermark.origin);
      out << '}';
    }
    if (d.risingWaveAppendOnly) {
      key("risingWaveAppendOnly");
      value(true);
    }
    if (d.risingWaveEmit) {
      key("risingWaveEmit");
      value(std::string(*d.risingWaveEmit == RisingWaveEmit::OnWindowClose ? "ON WINDOW CLOSE" : "ON UPDATE"));
    }
    if (d.materializeView) {
      const auto &view = *d.materializeView;
      key("materializeView");
      out << "{\"cluster\":";
      value(view.cluster);
      const auto list = [&](const char *label, const auto &columns) {
        key(label);
        out << '[';
        for (std::size_t i = 0; i < columns.size(); ++i) {
          if (i) out << ',';
          value(columns[i].name);
        }
        out << ']';
      };
      list("assertNotNull", view.assertNotNull);
      list("partitionBy", view.partitionBy);
      out << '}';
    }
    if (d.mppLayout) {
      const auto &layout = *d.mppLayout;
      key("mppLayout");
      out << "{\"range\":";
      range(layout.origin);
      const auto list = [&](const char *label, const auto &columns) {
        if (columns.empty()) return;
        key(label);
        out << '[';
        bool first = true;
        for (const auto &column : columns) {
          if (!first) out << ',';
          first = false;
          value(column);
        }
        out << ']';
      };
      list("distributionColumns", layout.distributionColumns);
      if (layout.placement) {
        key("placement");
        constexpr const char *placements[]{"HASH", "RANDOMLY", "REPLICATED", "MODULO"};
        value(std::string(placements[static_cast<std::size_t>(*layout.placement)]));
      }
      if (layout.targetGroup) {
        key("targetGroup");
        value(layout.targetGroup);
      }
      list("targetNodes", layout.targetNodes);
      if (!layout.distributionOperatorClasses.empty()) {
        key("distributionOperatorClasses");
        out << '[';
        for (std::size_t i = 0; i < layout.distributionOperatorClasses.size(); ++i) {
          if (i) out << ',';
          out << '[';
          const auto &parts = layout.distributionOperatorClasses[i];
          for (std::size_t j = 0; j < parts.size(); ++j) {
            if (j) out << ',';
            value(parts[j]);
          }
          out << ']';
        }
        out << ']';
      }
      list("partitionColumns", layout.partitionColumns);
      list("sortColumns", layout.sortColumns);
      if (layout.segmentation) {
        key("segmentation");
        out << layout.segmentation;
      }
      if (layout.replicated) {
        key("replicated");
        out << "true";
      }
      if (layout.primaryIndex) {
        key("primaryIndex");
        const auto index = *layout.primaryIndex;
        value(std::string(index == TeradataPrimaryIndex::None ? "NONE" :
                          index == TeradataPrimaryIndex::Unique ? "UNIQUE" : "NONUNIQUE"));
      }
      if (layout.primaryIndexName) {
        key("primaryIndexName");
        value(*layout.primaryIndexName);
      }
      out << '}';
    }
    if (d.hanaStorage) {
      const auto &storage = *d.hanaStorage;
      key("hanaStorage");
      out << '{';
      if (storage.store) {
        out << "\"store\":";
        value(std::string(*storage.store == HanaTableStore::Row ? "ROW" : "COLUMN"));
      }
      if (storage.loadUnit) {
        if (storage.store) out << ',';
        out << "\"loadUnit\":";
        const auto unit = *storage.loadUnit;
        value(std::string(unit == HanaLoadUnit::Page ? "PAGE" :
                          unit == HanaLoadUnit::Column ? "COLUMN" : "DEFAULT"));
      }
      out << '}';
    }
    if (d.phoenixLayout) {
      const auto &layout = *d.phoenixLayout;
      key("phoenixLayout");
      out << "{\"range\":";
      range(layout.origin);
      if (layout.saltBuckets) {
        key("saltBuckets");
        out << *layout.saltBuckets;
      }
      if (layout.immutableRows) {
        key("immutableRows");
        out << (*layout.immutableRows ? "true" : "false");
      }
      key("splitPoints");
      out << '[';
      for (std::size_t i = 0; i < layout.splitPoints.size(); ++i) {
        if (i) out << ',';
        out << layout.splitPoints[i];
      }
      out << "]}";
    }
    if (d.lakehouseLayout) {
      const auto &layout = *d.lakehouseLayout;
      key("lakehouseLayout");
      out << "{\"range\":";
      range(layout.origin);
      key("partitions");
      out << '[';
      bool first = true;
      for (const auto &part : layout.partitions) {
        if (!first) out << ',';
        first = false;
        out << "{\"column\":";
        value(part.column);
        key("transform");
        const char *transform = "IDENTITY";
        switch (part.transform) {
        case LakehouseTransform::Identity: break;
        case LakehouseTransform::Year: transform = "YEAR"; break;
        case LakehouseTransform::Month: transform = "MONTH"; break;
        case LakehouseTransform::Day: transform = "DAY"; break;
        case LakehouseTransform::Hour: transform = "HOUR"; break;
        case LakehouseTransform::Bucket: transform = "BUCKET"; break;
        case LakehouseTransform::Truncate: transform = "TRUNCATE"; break;
        }
        value(std::string(transform));
        if (part.size) {
          key("size");
          out << *part.size;
        }
        key("range");
        range(part.origin);
        out << '}';
      }
      out << ']';
      key("localSort");
      list(layout.localSort);
      const auto expressions = [&](const char *label, const std::vector<ExprId> &keys) {
        if (keys.empty()) return;
        key(label);
        out << '[';
        bool comma = false;
        for (const auto expression : keys) {
          if (comma) out << ',';
          comma = true;
          out << expression;
        }
        out << ']';
      };
      expressions("clustering", layout.clustering);
      if (layout.clusteringMethod) {
        key("clusteringMethod");
        value(std::string(*layout.clusteringMethod == LakehouseClustering::Hilbert ? "HILBERT" : "LINEAR"));
      }
      expressions("partitionExpressions", layout.partitionExpressions);
      if (!layout.fileFormat.empty()) { key("fileFormat"); value(layout.fileFormat); }
      if (layout.location) { key("location"); value(*layout.location); }
      out << '}';
    }
    if (d.tabletCount) {
      key("tabletCount");
      out << *d.tabletCount;
    }
    if (!d.yugabyteSplitPoints.empty()) {
      key("yugabyteSplitPoints");
      out << '[';
      bool first = true;
      for (const auto &point : d.yugabyteSplitPoints) {
        if (!first) out << ',';
        first = false;
        out << "{\"origin\":";
        range(point.origin);
        out << ",\"bounds\":[";
        bool firstBound = true;
        for (const auto &bound : point.bounds) {
          if (!firstBound) out << ',';
          firstBound = false;
          out << "{\"kind\":";
          value(std::string(bound.kind == YugabyteSplitBoundKind::Minimum ? "MINVALUE" :
                            bound.kind == YugabyteSplitBoundKind::Maximum ? "MAXVALUE" : "expression"));
          key("expression"); out << bound.expression;
          key("origin"); range(bound.origin);
          out << '}';
        }
        out << "]}";
      }
      out << ']';
    }
    if (d.olap) {
      const auto &layout = *d.olap;
      key("olapLayout");
      out << "{\"key\":" << int(layout.key);
      key("keyColumns"); list(layout.keyColumns);
      key("distribution"); out << int(layout.distribution);
      key("distributionColumns"); list(layout.distributionColumns);
      key("sortColumns"); list(layout.sortColumns);
      if (layout.buckets) { key("buckets"); out << *layout.buckets; }
      key("automaticBuckets"); value(layout.automaticBuckets);
      key("properties"); out << '{';
      bool comma = false;
      for (const auto &[name, property] : layout.properties) {
        if (comma) out << ',';
        comma = true;
        value(name); out << ':'; value(property);
      }
      out << "}}";
    }
    if (d.indexScope != IndexScope::Unspecified) {
      key("indexScope");
      value(std::string(d.indexScope == IndexScope::Local ? "local" : "global"));
    }
    if (d.tiDbTtl) {
      const auto &ttl = *d.tiDbTtl;
      key("tiDbTtl");
      out << "{\"remove\":";
      value(ttl.remove);
      key("enabled");
      value(ttl.enabled);
      key("jobInterval");
      out << ttl.jobInterval;
      if (ttl.rule) {
        key("column");
        value(ttl.rule->column);
        key("amount");
        out << ttl.rule->amount;
        key("unit");
        value(std::string(intervalUnitName(ttl.rule->unit)));
      }
      key("origin");
      range(ttl.origin);
      out << '}';
    }
    if (!d.distribution.empty()) {
      key("distribution");
      out << '[';
      comma = false;
      for (const auto &option : d.distribution) {
        if (comma) out << ',';
        comma = true;
        out << "{\"kind\":";
        value(std::string(distributionOptionName(option.kind)));
        key("value");
        if (const auto *number = std::get_if<std::uint64_t>(&option.value)) out << *number;
        else if (const auto *name = std::get_if<std::string>(&option.value)) value(*name);
        else out << "null";
        key("origin");
        range(option.origin);
        out << '}';
      }
      out << ']';
    }
    if (!d.oceanBaseTableGroupMembers.empty()) {
      key("oceanBaseTableGroupMembers");
      out << '[';
      comma = false;
      for (const auto &member : d.oceanBaseTableGroupMembers) {
        if (comma) out << ',';
        comma = true;
        out << "{\"table\":";
        list(member.table);
        key("origin");
        range(member.origin);
        out << '}';
      }
      out << ']';
    }
    if (d.partitionOperation) {
      const auto &operation = *d.partitionOperation;
      key("partitionOperation"); out << "{\"kind\":";
      value(std::string(partitionOperationName(operation.kind)));
      key("all"); value(operation.all);
      key("targets"); list(operation.targets);
      key("count");
      if (operation.count) out << *operation.count; else out << "null";
      if (operation.partitionMethod) {
        const auto method = *operation.partitionMethod;
        key("partitionMethod");
        value(std::string(method == PartitionMethod::Range ? "range" : method == PartitionMethod::List ? "list" : "hash"));
        key("definitions"); partitionDefinitions(operation.definitions);
      }
      key("exchangeTable"); list(operation.exchangeTable);
      key("validation");
      if (operation.validation) value(*operation.validation); else out << "null";
      key("origin"); range(operation.origin);
      out << '}';
    }
    if (d.partition) {
      key("partition");
      mysqlPartition(*d.partition);
    }
    if (!d.postgresSequenceType.empty()) {
      key("postgresSequenceType");
      value(d.postgresSequenceType);
    }
    if (d.h2SequenceType) {
      key("h2SequenceType");
      type(*d.h2SequenceType);
    }
    if (d.mariaDbSequenceType) {
      key("mariaDbSequenceType");
      type(*d.mariaDbSequenceType);
    }
    if (d.auroraDsqlSequence) auroraDsqlSequence(*d.auroraDsqlSequence, "auroraDsqlSequence");
    sequenceOptions(d.sequenceOptions);
    out << '}';
  }
};
} // namespace
void dumpDdl(std::ostream &out, const Compilation &c, const DdlSyntax &ddl) {
  DdlJson writer(out, c);
  writer.ddl(ddl);
}
void dumpDdl(std::ostream &out, const Compilation &c, const ModelDdl &ddl) {
  DdlJson writer(out, c);
  writer.ddl(ddl);
}
} // namespace quesail::sql::compiler

namespace quesail::sql::compiler {
void dumpTypeSpec(std::ostream &out,const Compilation &c,const BasicTypeSpec<QualifiedName> &type) {DdlJson(out,c).type(type);}
void dumpTypeSpec(std::ostream &out,const Compilation &c,const BasicTypeSpec<std::vector<std::string>> &type) {DdlJson(out,c).type(type);}
}
