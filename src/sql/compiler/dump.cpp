#include "vitess_inspection.hpp"
#include "cockroach_explain.hpp"
#include "bounded_output.hpp"
#include "conversion_internal.hpp"
#include "firebird_session.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "postgres_explain.hpp"
#include "postgres_privileges.hpp"
#include "postgres_role.hpp"
#include "oracle_privileges.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_session.hpp"
#include "mysql_file_transfer.hpp"
#include "mysql_replication.hpp"
#include "parser.hpp"
#include "oracle_collection.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <array>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <utility>

namespace quesail::sql::compiler {
void dumpDdl(std::ostream &, const Compilation &, const DdlSyntax &);
void dumpDdl(std::ostream &, const Compilation &, const ModelDdl &);
void dumpTypeSpec(std::ostream &,const Compilation &,const BasicTypeSpec<QualifiedName> &);
void dumpTypeSpec(std::ostream &,const Compilation &,const BasicTypeSpec<std::vector<std::string>> &);
namespace {
std::string json(std::string_view text) {
  std::ostringstream out;
  out << '"';
  for (unsigned char c : text) {
    if (c == '"' || c == '\\')
      out << '\\' << char(c);
    else if (c < 32)
      out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(c)
          << std::dec;
    else
      out << char(c);
  }
  out << '"';
  return out.str();
}
void setJson(std::ostream &out, const std::optional<SetOperation> &set) {
  if (!set)
    return;
  out << ",\"setOperation\":{\"operator\":"
      << json(set->kind == SetKind::Union       ? "UNION"
              : set->kind == SetKind::Intersect ? "INTERSECT"
                                                : "EXCEPT")
      << ",\"all\":" << (set->all ? "true" : "false")
      << ",\"recursive\":" << (set->recursive ? "true" : "false")
      << ",\"left\":" << set->left << ",\"right\":" << set->right;
  if (set->mySqlTrailingRowLocks) out << ",\"mySqlTrailingRowLocks\":" << set->mySqlTrailingRowLocks;
  if (set->mySqlSharedCtes) out << ",\"mySqlSharedCtes\":true";
  out << '}';
}
void windowJson(std::ostream &out, const std::optional<WindowSpec> &spec) {
  if (!spec)
    return;
  out << ",\"window\":{\"partitions\":" << spec->partitions
      << ",\"ordering\":[";
  for (std::size_t i = 0; i < spec->ordering.size(); ++i) {
    if (i)
      out << ',';
    const auto &item = spec->ordering[i];
    out << "{\"descending\":" << (item.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (item.explicitAscending?"true":"false")
        << ",\"nulls\":" << json(item.nulls) << '}';
  }
  out << "],\"frameUnit\":" << json(spec->frameUnit)
      << ",\"between\":" << (spec->between ? "true" : "false")
      << ",\"start\":" << int(spec->start) << ",\"end\":" << int(spec->end)
      << ",\"exclusion\":" << json(windowExclusionName(spec->exclusion))
      << '}';
}
void windowNullTreatmentJson(std::ostream &out, const std::optional<WindowNullTreatmentSyntax> &treatment) {
  if (!treatment) return;
  out << ",\"windowNullTreatment\":{\"mode\":" << json(windowNullTreatmentName(treatment->mode))
      << ",\"range\":[" << treatment->origin.begin << ',' << treatment->origin.end << "]}";
}
void windowValuePositionJson(std::ostream &out, const std::optional<WindowValuePositionSyntax> &position) {
  if (!position) return;
  out << ",\"windowValuePosition\":{\"direction\":" << json(windowValuePositionName(position->direction))
      << ",\"range\":[" << position->origin.begin << ',' << position->origin.end << "]}";
}
void windowSourceJson(std::ostream &out,const std::optional<WindowSource> &source) {
  if (!source) return;
  out << ",\"windowSource\":{\"reference\":" << json(source->reference)
      << ",\"bare\":" << (source->bare?"true":"false") << ",\"keys\":" << source->keys;
  windowJson(out,source->specification);
  out << '}';
}
void withinGroupJson(std::ostream &out,const std::shared_ptr<const WindowOrdering> &order) {
  if (!order) return;
  out << ",\"withinGroup\":{\"descending\":" << (order->descending?"true":"false")
      << ",\"nulls\":" << json(order->nulls) << '}';
}
// Keep these tables outside the templated emitters for MinGW GCC 8.
constexpr std::array<const char *, 3> postgresJsonFunctions{{"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"}};
constexpr std::array<const char *, 3> postgresJsonFormats{{"default", "JSON", "JSON ENCODING UTF8"}};
constexpr std::array<const char *, 4> postgresJsonWrappers{{"default", "without", "conditional", "unconditional"}};
constexpr std::array<const char *, 3> postgresJsonQuotes{{"default", "keep", "omit"}};
constexpr std::array<const char *, 9> postgresJsonResponses{{
    "unspecified", "NULL", "ERROR", "DEFAULT", "TRUE", "FALSE", "UNKNOWN", "EMPTY ARRAY", "EMPTY OBJECT"}};
constexpr std::array<const char *, 4> postgresJsonColumnKinds{{"path", "exists", "ordinality", "nested"}};

template<class Name, class Spelling>
void postgresJsonCall(std::ostream &out,
                      const std::shared_ptr<const BasicPostgresJsonCall<Name>> &syntax,
                      Spelling spelling) {
  if (!syntax) return;
  out << ",\"postgresJson\":{\"function\":" << json(postgresJsonFunctions.at(std::size_t(syntax->function)))
      << ",\"inputFormat\":" << json(postgresJsonFormats.at(std::size_t(syntax->inputFormat)))
      << ",\"returnFormat\":" << json(postgresJsonFormats.at(std::size_t(syntax->outputFormat)))
      << ",\"wrapper\":" << json(postgresJsonWrappers.at(std::size_t(syntax->wrapper)))
      << ",\"quotes\":" << json(postgresJsonQuotes.at(std::size_t(syntax->quotes)))
      << ",\"onEmpty\":" << json(postgresJsonResponses.at(std::size_t(syntax->onEmpty)))
      << ",\"onError\":" << json(postgresJsonResponses.at(std::size_t(syntax->onError)))
      << ",\"passing\":[";
  bool first = true;
  for (const auto &argument : syntax->passing) {
    if (!first) out << ',';
    first = false;
    out << "{\"name\":" << json(spelling(argument.name))
        << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(argument.format))) << '}';
  }
  out << "]}";
}
void postgresJsonPredicateJson(std::ostream &out, const std::optional<PostgresJsonPredicate> &predicate) {
  if (!predicate) return;
  constexpr auto keys = std::array{"default", "withUnique", "withoutUnique"};
  const auto kind = postgresJsonPredicateKindName(predicate->kind);
  out << ",\"postgresJsonPredicate\":{\"kind\":" << json(kind.empty() ? "default" : kind)
      << ",\"keys\":" << json(keys.at(std::size_t(predicate->keys)))
      << ",\"negated\":" << (predicate->negated ? "true" : "false") << '}';
}
void sqlServerFullTextJson(std::ostream &out, const SqlServerFullTextPredicate *predicate) {
  if (!predicate) return;
  using Target = SqlServerFullTextTarget;
  const char *target = "column";
  switch (predicate->target) {
  case Target::Column: break;
  case Target::Columns: target = "columns"; break;
  case Target::AllColumns: target = "allColumns"; break;
  case Target::Property: target = "property"; break;
  }
  out << ",\"sqlServerFullText\":{\"target\":" << json(target);
  if (predicate->property) {
    const auto &property = *predicate->property;
    out << ",\"property\":" << json(property.name)
        << ",\"unicodeProperty\":" << (property.unicodeString ? "true" : "false")
        << ",\"propertyRange\":[" << property.origin.begin << ',' << property.origin.end << ']';
  }
  out << '}';
}
void mySqlFullTextJson(std::ostream &out, std::optional<MySqlFullTextMode> mode) {
  if (!mode) return;
  const auto name = mySqlFullTextModeName(*mode);
  out << ",\"mySqlFullText\":{\"mode\":" << json(name.empty() ? "DEFAULT" : name) << '}';
}
void aggregateInputOrderJson(std::ostream &out,
                                const std::shared_ptr<const AggregateInputOrder> &aggregate) {
  if (!aggregate) return;
  out << (aggregate->placement == AggregateOrderPlacement::WithinGroup
              ? ",\"withinGroupOrder\":{\"arguments\":"
              : ",\"postgresAggregateOrder\":{\"arguments\":") << aggregate->arguments
      << ",\"ordering\":[";
  for (std::size_t i = 0; i < aggregate->ordering.size(); ++i) {
    if (i) out << ',';
    const auto &key = aggregate->ordering[i];
    out << "{\"descending\":" << (key.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (key.explicitAscending ? "true" : "false")
        << ",\"nulls\":\"" << key.nulls << "\"}";
  }
  out << "]}";
}
template<class Expression>
void oracleIteratorJson(std::ostream &out, const Compilation &c, const Expression &expression) {
  if (expression.oracleIteratorSymbol) out << ",\"oracleIteratorSymbol\":" << expression.oracleIteratorSymbol;
  if (const auto &cursor = expression.oracleIteratorCursor)
    out << ",\"oracleIteratorCursor\":{\"cursor\":" << cursor->cursor << ",\"variable\":" << cursor->variable
        << ",\"weak\":" << (cursor->weak ? "true" : "false") << '}';
  const auto &iterator = expression.oracleAssociativeIteration;
  if (!iterator) return;
  const auto association = iterator->association == OracleIteratorAssociation::ExplicitIndex ? "index" :
      iterator->association == OracleIteratorAssociation::Sequence ? "sequence" : "iterand";
  const auto iterand = [&](const auto &binding) {
    out << "\"name\":" << json(binding.name) << ",\"symbol\":" << binding.symbol
        << ",\"origin\":[" << binding.origin.begin << ',' << binding.origin.end << ']';
    if (binding.declaredType) {
      out << ",\"iterandType\":";
      dumpTypeSpec(out, c, *binding.declaredType);
    }
    if (binding.writable) out << ",\"mutable\":" << (*binding.writable ? "true" : "false");
  };
  out << ",\"oracleIterator\":{";
  iterand(iterator->iterand);
  if (iterator->valueIterand) {
    out << ",\"valueIterand\":{";
    iterand(*iterator->valueIterand);
    out << '}';
  }
  out << ",\"association\":" << json(association);
  const auto operand = [&](const char *label, std::optional<std::size_t> position) {
    if (position) out << ',' << json(label) << ':' << expression.operands.at(*position);
  };
  operand("index", iterator->index);
  out << ",\"value\":" << expression.operands.back() << ",\"controls\":[";
  for (std::size_t i = 0; i < iterator->controls.size(); ++i) {
    if (i) out << ',';
    const auto &control = iterator->controls[i];
    out << "{\"first\":" << expression.operands.at(control.first);
    switch (control.source) {
    case OracleIteratorSource::Scalar: break;
    case OracleIteratorSource::Values: out << ",\"source\":\"values\""; break;
    case OracleIteratorSource::Indices: out << ",\"source\":\"indices\""; break;
    case OracleIteratorSource::Pairs: out << ",\"source\":\"pairs\""; break;
    }
    if (control.reverse) out << ",\"reverse\":true";
    if (control.repeat) out << ",\"repeat\":true";
    operand("upper", control.upper);
    operand("step", control.step);
    operand("while", control.stoppingPredicate);
    operand("when", control.filter);
    out << '}';
  }
  out << "]}";
}
void oracleListAggJson(std::ostream &out, const std::shared_ptr<const OracleListAgg> &list) {
  if (!list) return;
  static constexpr const char *overflow[] = {"default", "error", "truncate"};
  static constexpr const char *count[] = {"default", "withCount", "withoutCount"};
  out << ",\"oracleListAgg\":{\"arguments\":" << list->arguments
      << ",\"overflow\":" << json(overflow[static_cast<std::size_t>(list->overflow)])
      << ",\"count\":" << json(count[static_cast<std::size_t>(list->count)])
      << ",\"indicator\":" << (list->indicator ? "true" : "false") << ",\"ordering\":[";
  bool comma = false;
  for (const auto &order : list->ordering) {
    if (comma) out << ',';
    comma = true;
    out << "{\"descending\":" << (order.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (order.explicitAscending ? "true" : "false")
        << ",\"nulls\":" << json(order.nulls) << '}';
  }
  out << "]}";
}
void groupConcatJson(std::ostream &out, const std::shared_ptr<const MySqlGroupConcat> &aggregate) {
  if (!aggregate) return;
  static constexpr const char *separators[] = {"default", "text", "hexadecimal"};
  static constexpr const char *limits[] = {"none", "count", "countOffset", "offsetCount"};
  out << ",\"mysqlGroupConcat\":{\"arguments\":" << aggregate->arguments
      << ",\"separator\":" << json(separators[static_cast<std::size_t>(aggregate->separator)])
      << ",\"limit\":" << json(limits[static_cast<std::size_t>(aggregate->limit)]);
  if (aggregate->separator == GroupConcatSeparator::Hexadecimal)
    out << ",\"hexSeparator\":" << json(aggregate->hexSeparator);
  out << ",\"ordering\":[";
  for (std::size_t i = 0; i < aggregate->ordering.size(); ++i) {
    if (i) out << ',';
    const auto &order = aggregate->ordering[i];
    out << "{\"descending\":" << (order.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (order.explicitAscending ? "true" : "false")
        << ",\"parenthesizedLiteral\":" << (order.parenthesizedLiteral ? "true" : "false") << '}';
  }
  out << "]}";
}
template<class Name, class WriteName>
void duckDbLambdaJson(std::ostream &out,
                     const std::shared_ptr<const std::vector<DuckDbLambdaParameter<Name>>> &parameters,
                     std::uint32_t reference, WriteName writeName) {
  if (reference) out << ",\"lambdaSymbol\":" << reference;
  if (!parameters) return;
  out << ",\"lambdaParameters\":[";
  for (std::size_t i = 0; i < parameters->size(); ++i) {
    if (i) out << ',';
    const auto &parameter = parameters->at(i);
    out << "{\"name\":" << json(writeName(parameter.name)) << ",\"symbol\":" << parameter.symbol << '}';
  }
  out << ']';
}
template<class Wildcard>
void duckDbColumnsJson(std::ostream &out, const std::shared_ptr<const DuckDbColumnSelection<Wildcard>> &selection) {
  if (!selection) return;
  const auto kind = selection->kind;
  out << ",\"duckDbColumns\":{\"selection\":"
      << json(kind == DuckDbColumnSelectionKind::Star ? "star" :
              kind == DuckDbColumnSelectionKind::Names ? "names" :
              kind == DuckDbColumnSelectionKind::Regex ? "regex" :
              kind == DuckDbColumnSelectionKind::Lambda ? "lambda" : "computed");
  if (!selection->literals.empty()) {
    out << ",\"literals\":[";
    for (std::size_t i = 0; i < selection->literals.size(); ++i) {
      if (i) out << ',';
      out << json(selection->literals[i].value);
    }
    out << ']';
  }
  if (selection->wildcard) {
    const auto &wildcard = *selection->wildcard;
    out << ",\"excludedColumns\":" << wildcard.excludedColumns.size()
        << ",\"replacements\":" << wildcard.replacements.size()
        << ",\"renames\":" << wildcard.renames.size();
  }
  out << '}';
}
void mySqlJsonValueJson(std::ostream &out, const std::shared_ptr<const MySqlJsonValueSpec> &syntax) {
  if (!syntax) return;
  const auto label = [](JsonValueResponse mode) {
    switch (mode) {
    case JsonValueResponse::Unspecified: return "unspecified";
    case JsonValueResponse::Null: return "null";
    case JsonValueResponse::Error: return "error";
    case JsonValueResponse::Default: return "default";
    }
    return "unknown";
  };
  out << ",\"mySqlJsonValue\":{\"onEmpty\":" << json(label(syntax->onEmpty))
      << ",\"onError\":" << json(label(syntax->onError))
      << ",\"characterSet\":" << json(syntax->characterSet)
      << ",\"pathIntroducer\":" << json(syntax->pathIntroducer) << '}';
}
void constructorJson(std::ostream &out,const std::optional<JsonConstructorSpec> &spec) {
  if (!spec) return;
  const auto policy=spec->nullPolicy==JsonNullPolicy::NullOnNull?"NULL ON NULL":
                    spec->nullPolicy==JsonNullPolicy::AbsentOnNull?"ABSENT ON NULL":"DEFAULT";
  out << ",\"jsonConstructor\":{\"nullPolicy\":" << json(policy)
      << ",\"returningJson\":" << (spec->returningJson?"true":"false");
  if (spec->aggregate) out << ",\"aggregate\":true";
  if (spec->ordering) {
    out << ",\"ordering\":[";
    bool first = true;
    for (const auto &item : *spec->ordering) {
      if (!first) out << ',';
      first = false;
      out << "{\"descending\":" << (item.descending ? "true" : "false")
          << ",\"explicitAscending\":" << (item.explicitAscending ? "true" : "false") << '}';
    }
    out << ']';
  }
  out << '}';
}
void intervalJson(std::ostream &out,const std::shared_ptr<const IntervalSpec> &spec) {
  if(!spec)return;
  out<<",\"interval\":{\"leading\":"<<json(intervalFieldName(spec->leading))
     <<",\"trailing\":"<<json(intervalFieldName(spec->trailing))
     <<",\"mysqlUnit\":"<<json(intervalUnitName(spec->mysqlUnit))
     <<",\"prefixPrecision\":"<<(spec->prefixPrecision?"true":"false");
  if(spec->leadingPrecision)out<<",\"leadingPrecision\":"<<*spec->leadingPrecision;
  if(spec->fractionalPrecision)out<<",\"fractionalPrecision\":"<<*spec->fractionalPrecision;
  out<<'}';
}
const char *kind(ExprKind k) {
  switch (k) {
  case ExprKind::Name:
    return "name";
  case ExprKind::Number:
    return "number";
  case ExprKind::String:
    return "string";
  case ExprKind::TypedLiteral:
    return "typedLiteral";
  case ExprKind::Interval:return "interval";
  case ExprKind::Extract:return "extract";
  case ExprKind::Null:
    return "null";
  case ExprKind::Boolean:
    return "boolean";
  case ExprKind::Variable:
    return "variable";
  case ExprKind::MySqlUserVariableAssignment:
    return "mysqlUserVariableAssignment";
  case ExprKind::Parameter:
    return "parameter";
  case ExprKind::Star:
    return "star";
  case ExprKind::Unary:
    return "unary";
  case ExprKind::HierarchyValue:
    return "hierarchyValue";
  case ExprKind::OracleCursorAttribute:
    return "oracleCursorAttribute";
  case ExprKind::OracleExceptionStatus:
    return "oracleExceptionStatus";
  case ExprKind::MariaDbTriggerPredicate:
    return "mariaDbTriggerPredicate";
  case ExprKind::OracleRecordField:
    return "oracleRecordField";
  case ExprKind::OracleNestedCollectionElement:
    return "oracleNestedCollectionElement";
  case ExprKind::OracleReturningColumn:
    return "oracleReturningColumn";
  case ExprKind::OracleSequenceValue:
    return "oracleSequenceValue";
  case ExprKind::SequenceValue:
    return "sequenceValue";
  case ExprKind::PostgresMultiUnnest:
    return "postgresMultiUnnest";
  case ExprKind::PostgresSubstring:
    return "postgresSubstring";
  case ExprKind::SqlTrim:
    return "trim";
  case ExprKind::Binary:
    return "binary";
  case ExprKind::LikeEscape:
    return "likeEscape";
  case ExprKind::Call:
    return "call";
  case ExprKind::NamedArgument:
    return "namedArgument";
  case ExprKind::OracleAssociativeChoice:
    return "oracleAssociativeChoice";
  case ExprKind::OracleAssociativeIterator:
    return "oracleAssociativeIterator";
  case ExprKind::OracleIteratorQuery:
    return "oracleIteratorQuery";
  case ExprKind::OracleIteratorDynamicQuery:
    return "oracleIteratorDynamicQuery";
  case ExprKind::OracleIteratorCursor:
    return "oracleIteratorCursor";
  case ExprKind::OutputArgument:
    return "outputArgument";
  case ExprKind::BinaryLiteral:
    return "binaryLiteral";
  case ExprKind::Window:
    return "window";
  case ExprKind::AggregateFilter:
    return "aggregateFilter";
  case ExprKind::Collate:
    return "collate";
  case ExprKind::AtTimeZone:
    return "atTimeZone";
  case ExprKind::Cast:
    return "cast";
  case ExprKind::Convert:
    return "convert";
  case ExprKind::HsqlDbPeriodPredicate:
    return "hsqldb-period-predicate";
  case ExprKind::HsqlDbRowOverlaps:
    return "hsqldb-row-overlaps";
  case ExprKind::Between:
    return "between";
  case ExprKind::In:
    return "in";
  case ExprKind::IsNull:
    return "isNull";
  case ExprKind::PostgresJsonPredicate:
    return "postgresJsonPredicate";
  case ExprKind::TruthTest:
    return "truthTest";
  case ExprKind::VitessOffset:
    return "vitessOffset";
  case ExprKind::VitessSequenceValue:
    return "vitessSequenceValue";
  case ExprKind::Db2iRelativeRecordNumber:
    return "db2iRelativeRecordNumber";
  case ExprKind::CouchbaseMissing:
    return "couchbaseMissing";
  case ExprKind::CouchbaseObject:
    return "couchbaseObject";
  case ExprKind::TrinoRowWildcard: return "trino-row-wildcard";
  case ExprKind::TrinoRelationOrRowWildcard: return "trino-relation-or-row-wildcard";
  case ExprKind::TrinoRowField:
    return "trino-row-field";
  case ExprKind::CouchbaseField:
    return "couchbaseField";
  case ExprKind::CouchbaseSlice:
    return "couchbaseSlice";
  case ExprKind::CouchbasePresenceTest:
    return "couchbasePresenceTest";
  case ExprKind::Case:
    return "case";
  case ExprKind::Subquery:
    return "subquery";
  case ExprKind::Exists:
    return "exists";
  case ExprKind::Default:
    return "default";
  case ExprKind::Row:
    return "row";
  case ExprKind::DuckDbLambda:
    return "DuckDbLambda";
  case ExprKind::CubridCollection:
    return "cubridCollection";
  case ExprKind::CubridCollectionPredicate:
    return "cubridCollectionPredicate";
  case ExprKind::CrateObject:
    return "crateObject";
  case ExprKind::ArrayConstructor:
    return "arrayConstructor";
  case ExprKind::Subscript:
    return "subscript";
  case ExprKind::PostgresCompositeField:
    return "composite-field";
  case ExprKind::PostgresCompositeWildcard:
    return "composite-wildcard";
  case ExprKind::SqlServerTypeMethod:
    return "sqlserver-type-method";
  case ExprKind::Db2SpecialRegister: return "db2SpecialRegister";
  case ExprKind::MergeAction:
    return "mergeAction";
  case ExprKind::Quantified:
    return "quantified";
  }
  return "unknown";
}
void range(std::ostream &out, SourceRange r);
void nativeUpsertJson(std::ostream &out, const std::optional<NativeUpsert> &upsert) {
  if (!upsert) return;
  const char *mode = "";
  switch (upsert->mode) {
  case NativeUpsertMode::Hana: mode = "hana"; break;
  case NativeUpsertMode::HanaPrimaryKey: mode = "hana-primary-key"; break;
  case NativeUpsertMode::HanaPredicate: mode = "hana-predicate"; break;
  case NativeUpsertMode::Phoenix: mode = "phoenix"; break;
  case NativeUpsertMode::YdbUpsert: mode = "ydb-upsert"; break;
  case NativeUpsertMode::YdbReplace: mode = "ydb-replace"; break;
  }
  out << ",\"nativeUpsert\":{\"mode\":" << json(mode) << ",\"range\":";
  range(out, upsert->origin);
  if (upsert->partition) out << ",\"partition\":" << *upsert->partition;
  out << '}';
}
void range(std::ostream &out, SourceRange r) {
  out << '[' << r.begin << ',' << r.end << ']';
}
template<class Name, class PrintNames>
void indexHintsJson(std::ostream &out, const std::vector<BasicIndexHint<Name>> &hints, PrintNames printNames) {
  if (hints.empty()) return;
  static constexpr const char *kinds[] = {"indexedBy", "notIndexed", "use", "force", "ignore"};
  static constexpr const char *scopes[] = {"default", "join", "orderBy", "groupBy"};
  out << ",\"indexHints\":[";
  bool comma = false;
  for (const auto &hint : hints) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(hint.kind)])
        << ",\"scope\":" << json(scopes[static_cast<std::size_t>(hint.scope)]) << ",\"indexes\":";
    printNames(hint.indexes);
    out << ",\"range\":";
    range(out, hint.origin);
    out << '}';
  }
  out << ']';
}
template<class Name, class PrintIndex, class PrintNames>
void sqlServerHintsJson(std::ostream &out, const std::vector<BasicSqlServerTableHint<Name>> &hints,
                        PrintIndex printIndex, PrintNames printNames) {
  if (hints.empty()) return;
  out << ",\"tableHints\":[";
  bool comma = false;
  for (const auto &hint : hints) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(sqlServerTableHintName(hint.kind)) << ",\"indexes\":[";
    bool separateIndex = false;
    for (const auto &index : hint.indexes) {
      if (separateIndex) out << ',';
      separateIndex = true;
      if (const auto *number = std::get_if<std::uint32_t>(&index)) out << *number;
      else printIndex(std::get<Name>(index));
    }
    out << "],\"seekColumns\":";
    printNames(hint.seekColumns);
    if (hint.spatialCells) out << ",\"spatialCells\":" << *hint.spatialCells;
    out << ",\"range\":";
    range(out, hint.origin);
    out << '}';
  }
  out << ']';
}
template<class Cte, class PrintName, class PrintNames>
void cteTraversalJson(std::ostream &out, const Cte &cte, PrintName printName, PrintNames printNames) {
  if (cte.search) {
    const auto &search = *cte.search;
    out << ",\"search\":{\"order\":" << json(search.order == CteSearchOrder::DepthFirst ? "depthFirst" : "breadthFirst")
        << ",\"keys\":";
    printNames(search.keys);
    out << ",\"sequenceColumn\":";
    printName(search.sequenceColumn);
    out << ",\"range\":";
    range(out, search.origin);
    out << '}';
  }
  if (cte.cycle) {
    const auto &cycle = *cte.cycle;
    out << ",\"cycle\":{\"keys\":";
    printNames(cycle.keys);
    out << ",\"markColumn\":";
    printName(cycle.markColumn);
    out << ",\"pathColumn\":";
    printName(cycle.pathColumn);
    out << ",\"markValue\":" << cycle.markValue << ",\"defaultValue\":" << cycle.defaultValue << ",\"range\":";
    range(out, cycle.origin);
    out << '}';
  }
}
template <typename T>
void numbers(std::ostream &out, const std::vector<T> &values) {
  out << '[';
  bool comma = false;
  for (auto value : values) {
    if (comma)
      out << ',';
    comma = true;
    out << value;
  }
  out << ']';
}
void strings(std::ostream &out, const std::vector<std::string> &values) {
  out << '[';
  bool comma = false;
  for (const auto &value : values) {
    if (comma)
      out << ',';
    comma = true;
    out << json(value);
  }
  out << ']';
}
void sqlTypeJson(std::ostream &out,const SqlType &type) {
  out << "{\"family\":" << json(typeFamilyName(type.family))
      << ",\"nullability\":" << json(nullabilityName(type.nullability))
      << ",\"timeZone\":" << json(timeZoneName(type.timeZone))
      << ",\"lengthUnit\":" << json(lengthUnitName(type.lengthUnit))
      << ",\"arrayDimensions\":" << type.arrayDimensions
      << ",\"sqliteAffinity\":" << (type.sqliteAffinity?"true":"false");
  auto number=[&](const char *key,const auto &value) {out<<",\""<<key<<"\":";if(value)out<<*value;else out<<"null";};
  if(type.family==TypeFamily::Interval) {
    out<<",\"intervalLeading\":"<<json(intervalFieldName(type.intervalLeading))
       <<",\"intervalTrailing\":"<<json(intervalFieldName(type.intervalTrailing))
       <<",\"intervalUnit\":"<<json(intervalUnitName(type.intervalUnit));
    number("intervalLeadingPrecision",type.intervalLeadingPrecision);
  }
  number("precision",type.precision);number("scale",type.scale);number("bits",type.bits);number("length",type.length);
  auto boolean=[&](const char *key,const auto &value) {out<<",\""<<key<<"\":";if(value)out<<(*value?"true":"false");else out<<"null";};
  boolean("unsigned",type.unsignedInteger);boolean("nationalCharacter",type.nationalCharacter);
  out<<",\"characterSet\":";strings(out,type.characterSet);out<<",\"collation\":";strings(out,type.collation);
  out<<",\"opaqueName\":";strings(out,type.opaqueName);out<<",\"opaqueArguments\":";strings(out,type.opaqueArguments);
  out<<",\"opaqueModifiers\":";strings(out,type.opaqueModifiers);out<<",\"flavor\":"<<json(type.flavor);
  if (type.structured) {
    out << ",\"structured\":{\"kind\":" << json(structuredTypeKindName(type.structured->kind))
        << ",\"names\":";
    strings(out, type.structured->names);
    out << ",\"fields\":[";
    for (std::size_t i = 0; i < type.structured->fields.size(); ++i) {
      if (i) out << ',';
      sqlTypeJson(out, type.structured->fields[i]);
    }
    out << "]}";
  }
  out << '}';
}
void namePartJson(std::ostream &out, const Compilation &c, const NamePart &part) {
  out << "{\"text\":" << json(c.ast.identifier(part.identifier))
      << ",\"quoted\":" << (part.quoted ? "true" : "false") << '}';
}
void names(std::ostream &out, const Compilation &c, const QualifiedName &name) {
  out << '[';
  bool comma = false;
  for (const auto &p : name) {
    if (comma)
      out << ',';
    comma = true;
    namePartJson(out, c, p);
  }
  out << ']';
}
void alias(std::ostream &out, const Compilation &c,
           const std::optional<NamePart> &p) {
  if (!p)
    out << "null";
  else
    names(out, c, {*p});
}
void samplingJson(std::ostream &out,const std::optional<TableSampling> &sampling) {
  if (!sampling) return;
  out << ",\"sampling\":{\"method\":\"" << tableSamplingMethodName(sampling->method)
      << "\",\"percent\":" << tableSamplePercent(sampling->milliPercent);
  if (sampling->repeatable) out << ",\"repeatable\":" << *sampling->repeatable;
  out << '}';
}
void clickHouseSamplingJson(std::ostream &out, const std::optional<ClickHouseSampling> &sample) {
  if (!sample) return;
  const auto ratio = [&](const ClickHouseSampleRatio &value) {
    out << "{\"numerator\":" << json(value.numerator);
    if (!value.denominator.empty())
      out << ",\"denominator\":" << json(value.denominator);
    out << '}';
  };
  out << ",\"clickHouseSampling\":{\"size\":";
  ratio(sample->size);
  if (sample->offset) {
    out << ",\"offset\":";
    ratio(*sample->offset);
  }
  out << '}';
}
void limitByJson(std::ostream &out, const std::optional<GroupedRowLimit> &limit) {
  if (!limit) return;
  out << ",\"limitBy\":{\"count\":" << limit->count << ",\"offset\":" << limit->offset
      << ",\"all\":" << (limit->all ? "true" : "false") << ",\"keys\":[";
  for (std::size_t i = 0; i < limit->keys.size(); ++i) {
    if (i) out << ',';
    out << limit->keys[i];
  }
  out << ']';
  if (!limit->order.empty()) {
    out << ",\"range\":";
    range(out, limit->origin);
    out << ",\"order\":[";
    for (std::size_t i = 0; i < limit->order.size(); ++i) {
      if (i) out << ',';
      const auto &item = limit->order[i];
      out << "{\"expression\":" << item.expression
          << ",\"descending\":" << (item.descending ? "true" : "false")
          << ",\"nulls\":" << json(item.nulls) << '}';
    }
    out << ']';
  }
  out << '}';
}
template <class Name, class WritePath>
void iotDbTreeJson(std::ostream &out, const std::optional<IoTDbTreeRead> &read, bool alignedWrite,
                   const std::shared_ptr<const BasicIoTDbTreeCommand<Name>> &command, WritePath writePath) {
  if (read) {
    constexpr const char *alignment[]{"DEFAULT", "TIME", "DEVICE"};
    out << ",\"iotDbRead\":{\"last\":" << (read->last ? "true" : "false")
        << ",\"alignment\":" << json(alignment[static_cast<std::size_t>(read->alignment)]);
    if (read->seriesLimit) out << ",\"seriesLimit\":" << *read->seriesLimit;
    if (read->seriesOffset) out << ",\"seriesOffset\":" << *read->seriesOffset;
    out << '}';
  }
  if (alignedWrite) out << ",\"iotDbAlignedWrite\":true";
  if (command) {
    constexpr const char *kinds[]{"SHOW DATABASES", "SHOW DEVICES", "SHOW TIMESERIES",
                                  "DELETE DATABASES", "DELETE TIMESERIES", "DELETE DATA"};
    out << ",\"iotDbCommand\":{\"kind\":" << json(kinds[static_cast<std::size_t>(command->kind)])
        << ",\"withDatabase\":" << (command->withDatabase ? "true" : "false") << ",\"paths\":[";
    bool first = true;
    for (const auto &path : command->paths) {
      if (!first) out << ',';
      first = false;
      out << "{\"parts\":";
      writePath(path.parts);
      out << ",\"wildcards\":";
      numbers(out, path.wildcards);
      out << '}';
    }
    out << "]}";
  }
}
template <class Name, class WriteName>
void manticoreOptionsJson(std::ostream &out,
    const std::shared_ptr<const std::vector<BasicManticoreQueryOption<Name>>> &options, WriteName writeName) {
  if (!options) return;
  out << ",\"manticoreOptions\":[";
  bool first = true;
  for (const auto &option : *options) {
    if (!first) out << ',';
    first = false;
    out << "{\"name\":";
    writeName(option.name);
    out << ",\"value\":" << option.value << ",\"weights\":[";
    bool firstWeight = true;
    for (const auto &[label, weight] : option.weights) {
      if (!firstWeight) out << ',';
      firstWeight = false;
      out << "{\"name\":";
      writeName(label);
      out << ",\"weight\":" << weight << '}';
    }
    out << "],\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << ']';
}
void tdengineWindowJson(std::ostream &out, const std::optional<TdengineWindow> &window) {
  if (!window) return;
  out << ",\"tdengineWindow\":{\"range\":";
  range(out, window->origin);
  const auto duration = [&](std::string_view label, const std::optional<TdengineDuration> &value) {
    if (!value) return;
    out << ',' << json(label) << ":{\"amount\":" << value->amount
        << ",\"unit\":" << json(std::string_view(&value->unit, 1)) << ",\"range\":";
    range(out, value->origin);
    out << '}';
  };
  duration("interval", window->interval);
  duration("offset", window->offset);
  duration("sliding", window->sliding);
  out << ",\"fillMode\":" << json(window->fillMode);
  const auto expressions = [&](std::string_view label, const std::vector<ExprId> &values) {
    out << ',' << json(label) << ":[";
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i) out << ',';
      out << values[i];
    }
    out << ']';
  };
  expressions("keys", window->keys);
  expressions("fillValues", window->fillValues);
  out << '}';
}
template<class Name, class ColumnName>
void questDbTimestampOverrideJson(std::ostream &out, const std::optional<BasicQuestDbTimestampOverride<Name>> &timestamp,
                                  ColumnName name) {
  if (!timestamp) return;
  out << ",\"questDbTimestampOverride\":{\"column\":" << json(name(timestamp->column)) << ",\"range\":";
  range(out, timestamp->origin);
  out << '}';
}

template<class Join, class Name>
void questDbTimeJoinJson(std::ostream &out, const Join &join, Name name) {
  if (!join) return;
  constexpr const char *kinds[]{"asof", "lt", "splice"};
  out << ",\"questDbTimeJoin\":{\"kind\":" << json(kinds[static_cast<std::size_t>(join->kind)])
      << ",\"range\":";
  range(out, join->origin);
  if (join->tolerance) {
    const auto &value = *join->tolerance;
    out << ",\"tolerance\":{\"amount\":" << value.amount
        << ",\"unit\":" << json(std::string(1, value.unit)) << ",\"range\":";
    range(out, value.origin);
    out << '}';
  }
  out << ",\"sameNameKeys\":[";
  bool comma = false;
  for (const auto &key : join->sameNameKeys) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(name(key.name)) << ",\"range\":";
    range(out, key.origin);
    out << '}';
  }
  out << "]}";
}

void questDbQueryJson(std::ostream &out, const std::optional<QuestDbLatest> &latest,
                      const std::optional<QuestDbSample> &sample) {
  if (latest) {
    out << ",\"questDbLatest\":{\"timestamp\":" << latest->timestamp << ",\"keys\":[";
    for (std::size_t i = 0; i < latest->keys.size(); ++i) {
      if (i) out << ',';
      out << latest->keys[i];
    }
    out << "],\"range\":";
    range(out, latest->origin);
    out << '}';
  }
  if (sample) {
    out << ",\"questDbSample\":{\"amount\":" << sample->amount
        << ",\"unit\":" << json(std::string_view(&sample->unit, 1)) << ",\"range\":";
    range(out, sample->origin);
    if (sample->alignment)
      out << ",\"alignment\":" << json(*sample->alignment == QuestDbSampleAlignment::Calendar
                                          ? "calendar" : "first-observation");
    out << ",\"fill\":[";
    for (std::size_t i = 0; i < sample->fill.size(); ++i) {
      if (i) out << ',';
      const auto &entry = sample->fill[i];
      const char *kind = "";
      switch (entry.kind) {
      case QuestDbFillKind::None: kind = "none"; break;
      case QuestDbFillKind::Null: kind = "null"; break;
      case QuestDbFillKind::Previous: kind = "previous"; break;
      case QuestDbFillKind::Linear: kind = "linear"; break;
      case QuestDbFillKind::Value: kind = "value"; break;
      }
      out << "{\"kind\":" << json(kind) << ",\"value\":" << entry.value << ",\"range\":";
      range(out, entry.origin);
      out << '}';
    }
    out << "]}";
  }
}
void sapAseIsolationJson(std::ostream &out, const std::optional<SapAseIsolation> &read) {
  if (!read) return;
  out << ",\"sapAseIsolation\":{\"level\":" << static_cast<unsigned>(read->level)
      << ",\"numeric\":" << (read->numeric ? "true" : "false") << ",\"range\":";
  range(out, read->origin);
  out << '}';
}

template<class Name, class WriteColumns>
void derbyCursorJson(std::ostream &out, const std::optional<BasicDerbyCursorClause<Name>> &cursor,
                     WriteColumns writeColumns) {
  if (!cursor) return;
  out << ",\"derbyCursor\":{\"range\":";
  range(out, cursor->origin);
  if (cursor->mode) {
    constexpr std::array<std::string_view, 3> modes{"READ ONLY", "FETCH ONLY", "UPDATE"};
    out << ",\"mode\":" << json(modes.at(static_cast<std::size_t>(*cursor->mode)));
  }
  if (cursor->isolation) out << ",\"isolation\":" << json(db2IsolationName(*cursor->isolation));
  if (!cursor->columns.empty()) {
    out << ",\"columns\":";
    writeColumns(cursor->columns);
  }
  out << '}';
}

void db2BusinessPortionJson(std::ostream &out, const std::optional<Db2BusinessPortion> &portion) {
  if (!portion) return;
  out << ",\"db2BusinessPortion\":{\"from\":" << portion->from << ",\"to\":" << portion->to
      << ",\"range\":";
  range(out, portion->origin);
  out << '}';
}
void db2ReadJson(std::ostream &out, const std::optional<Db2ReadOptions> &read) {
  if (!read) return;
  out << ",\"db2Read\":{\"range\":";
  range(out, read->origin);
  out << ",\"readOnly\":" << (read->readOnly ? "true" : "false");
  if (read->isolation) out << ",\"isolation\":" << json(db2IsolationName(*read->isolation));
  if (read->keepLocks) out << ",\"keepLocks\":" << json(db2KeepLocksName(*read->keepLocks));
  if (read->optimizeForRows) out << ",\"optimizeForRows\":" << *read->optimizeForRows;
  out << '}';
}
void db2IsolationJson(std::ostream &out, std::string_view key,
                      const std::optional<Db2IsolationSetting> &setting) {
  if (!setting) return;
  out << ',' << json(key) << ":{\"level\":"
      << json(setting->level ? db2IsolationName(*setting->level) : std::string_view("RESET"))
      << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
void db2LockTimeoutJson(std::ostream &out, const std::optional<Db2LockTimeoutSetting> &setting) {
  if (!setting) return;
  out << ",\"db2SetLockTimeout\":{";
  if (setting->seconds) out << "\"seconds\":" << *setting->seconds;
  else if (!setting->hostVariable.empty()) out << "\"hostVariable\":" << json(setting->hostVariable);
  else out << "\"databaseDefault\":true";
  out << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}

void firebirdTrapsJson(std::ostream &out, FirebirdDecFloatTraps traps) {
  out << '[';
  bool comma = false;
  for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i) {
    if (!(traps.mask & firebirdDecFloatTrapBit(i))) continue;
    if (comma) out << ',';
    out << json(firebirdDecFloatTrapNames[i]);
    comma = true;
  }
  out << ']';
}
void firebirdLiteralCharsetJson(std::ostream &out, const std::shared_ptr<const FirebirdLiteralCharset> &charset) {
  if (!charset) return;
  out << ",\"firebirdLiteralCharset\":{\"name\":" << json(charset->name) << ",\"range\":";
  range(out, charset->origin);
  out << '}';
}
void firebirdSessionJson(std::ostream &out, const std::optional<FirebirdSessionSyntax> &setting) {
  if (!setting) return;
  out << ",\"firebirdSession\":{";
  if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&setting->action)) {
    out << "\"rounding\":" << json(firebirdDecFloatRoundingName(*rounding));
  } else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&setting->action)) {
    out << "\"traps\":";
    firebirdTrapsJson(out, *traps);
  } else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&setting->action)) {
    out << "\"timeZone\":" << (zone->zone ? json(*zone->zone) : "null");
    if (zone->binary) out << ",\"binaryLiteral\":true";
    firebirdLiteralCharsetJson(out, zone->charset);
    out << ",\"zoneRange\":";
    range(out, zone->origin);
  } else out << "\"reset\":true";
  out << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}

template<class Name, class WriteName>
void rowLocksJson(std::ostream &out, const std::vector<BasicRowLock<Name>> &locks, WriteName write) {
  if (locks.empty()) return;
  out << ",\"rowLocks\":[";
  for (std::size_t i = 0; i < locks.size(); ++i) {
    if (i) out << ',';
    const auto &lock = locks[i];
    out << "{\"strength\":" << json(rowLockStrengthName(lock.strength))
        << ",\"wait\":" << json(rowLockWaitName(lock.wait))
        << ",\"legacyShare\":" << (lock.legacyShare ? "true" : "false");
    if (lock.checkAtCommit) out << ",\"checkAtCommit\":true";
    if (lock.waitSeconds) out << ",\"waitSeconds\":" << json(*lock.waitSeconds);
    if (lock.explicitWait)
      out << ",\"waitInterval\":" << json(lock.explicitWait->interval)
          << ",\"waitUnit\":" << json(rowLockWaitUnitName(lock.explicitWait->unit));
    out << ",\"targets\":[";
    for (std::size_t j = 0; j < lock.targets.size(); ++j) {
      if (j) out << ',';
      write(lock.targets[j]);
    }
    out << "]}";
  }
  out << ']';
}
void sqlServerOutputJson(std::ostream &out, const std::optional<SqlServerOutput> &output) {
  if (!output) return;
  out << ",\"sqlServerOutput\":{\"mode\":" << json(sqlServerOutputName(output->mode))
      << ",\"rowName\":" << output->rowName << ",\"rootName\":" << output->rootName
      << ",\"root\":" << (output->root ? "true" : "false")
      << ",\"includeNullValues\":" << (output->includeNullValues ? "true" : "false")
      << ",\"withoutArrayWrapper\":" << (output->withoutArrayWrapper ? "true" : "false")
      << ",\"typedXml\":" << (output->typedXml ? "true" : "false")
      << ",\"binaryBase64\":" << (output->binaryBase64 ? "true" : "false")
      << ",\"xmlData\":" << (output->xmlData ? "true" : "false")
      << ",\"xmlSchema\":" << (output->xmlSchema ? "true" : "false")
      << ",\"schemaNamespace\":" << output->schemaNamespace
      << ",\"elements\":" << static_cast<int>(output->elements) << '}';
}
void teradataSampleJson(std::ostream &out, const std::shared_ptr<const TeradataSample> &sample) {
  if (!sample) return;
  out << ",\"teradataSample\":{\"withReplacement\":" << (sample->withReplacement ? "true" : "false")
      << ",\"randomizedAllocation\":" << (sample->randomizedAllocation ? "true" : "false")
      << ",\"stratified\":" << (sample->stratified ? "true" : "false") << ",\"range\":";
  range(out, sample->origin);
  out << ",\"groups\":[";
  for (std::size_t i = 0; i < sample->groups.size(); ++i) {
    if (i) out << ',';
    const auto &group = sample->groups[i];
    out << "{\"predicate\":" << group.predicate << ",\"kind\":"
        << json(group.kind == TeradataSampleAmountKind::Count ? "count" : "fraction") << ",\"range\":";
    range(out, group.origin);
    out << ",\"amounts\":[";
    for (std::size_t j = 0; j < group.amounts.size(); ++j) {
      if (j) out << ',';
      const auto &amount = group.amounts[j];
      out << "{\"value\":" << json(amount.spelling) << ",\"range\":";
      range(out, amount.origin);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}
void exasolSkylineJson(std::ostream &out, const std::shared_ptr<const ExasolSkyline> &skyline) {
  if (!skyline) return;
  constexpr std::string_view kinds[]{"predicate", "high", "low", "group", "inverse", "plus", "prior-to"};
  out << ",\"exasolSkyline\":{\"root\":" << skyline->root << ",\"range\":";
  range(out, skyline->origin);
  out << ",\"partitionBy\":";
  numbers(out, skyline->partitionBy);
  out << ",\"terms\":[";
  bool first = true;
  for (const auto &term : skyline->terms) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(term.kind)])
        << ",\"expression\":" << term.expression << ",\"left\":" << term.left
        << ",\"right\":" << term.right << ",\"range\":";
    range(out, term.origin);
    out << '}';
  }
  out << "]}";
}
void hierarchyJson(std::ostream &out, const std::optional<OracleHierarchy> &tree) {
  if (!tree) return;
  out << ",\"hierarchy\":{\"startWith\":" << tree->startWith << ",\"connectBy\":" << tree->connectBy
      << ",\"noCycle\":" << (tree->noCycle ? "true" : "false")
      << ",\"orderSiblings\":" << (tree->orderSiblingsRange.end ? "true" : "false") << '}';
}
template<class Name,class WriteName>
void rowMatchJson(std::ostream &out,const std::optional<BasicRowMatch<Name>> &match,WriteName write) {
  if (!match) return;
  out << ",\"rowMatch\":{\"partition\":";
  if (match->partition) write(*match->partition);
  else out << "null";
  out << ",\"order\":";
  write(match->order);
  out << ",\"descending\":" << (match->descending?"true":"false")
      << ",\"nullOrdering\":" << json(match->nullOrdering) << ",\"measure\":";
  write(match->measure);
  out << ",\"variable\":";
  write(match->variable);
  out << ",\"testColumn\":";
  write(match->testColumn);
  out << ",\"comparison\":" << json(match->comparison) << ",\"threshold\":" << match->threshold << '}';
}
template<class Column, class WriteName>
void jsonTableColumnsJson(std::ostream &out, const Compilation &c,
                         const std::vector<Column> &columns, WriteName writeName,
                         std::size_t depth) {
  if (depth > c.options.limits.nesting)
    throw std::length_error("JSON_TABLE report nesting limit exceeded");
  out << '[';
  bool comma = false;
  for (const auto &column : columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(column.kind) << ",\"name\":";
    if (column.name) writeName(*column.name);
    else out << "null";
    out << ",\"path\":" << json(column.path) << ",\"type\":";
    dumpTypeSpec(out, c, column.type);
    out << ",\"onEmpty\":{\"kind\":" << int(column.onEmpty.kind) << ",\"json\":" << json(column.onEmpty.json)
        << "},\"onError\":{\"kind\":" << int(column.onError.kind) << ",\"json\":" << json(column.onError.json)
        << "},\"columns\":";
    jsonTableColumnsJson(out, c, column.children, writeName, depth+1);
    out << '}';
  }
  out << ']';
}
template<class Table, class WriteName>
void jsonTableJson(std::ostream &out, const Compilation &c,
                   const std::shared_ptr<const Table> &table, WriteName writeName) {
  if (!table) return;
  out << ",\"jsonTable\":{\"document\":" << table->document << ",\"path\":" << json(table->path)
      << ",\"documentTables\":";
  numbers(out, table->documentTables);
  out << ",\"columns\":";
  jsonTableColumnsJson(out, c, table->columns, writeName, 0);
  out << '}';
}
void oracleRowSourceJson(std::ostream &out, const OracleRowSource &row) {
  out << ",\"oracleRowSource\":{\"form\":"
      << json(row.form == OracleRowSource::Form::Function ? "function" : "collection")
      << ",\"value\":" << row.value << ",\"origin\":";
  range(out, row.origin);
  out << '}';
}
void trinoUnnestJson(std::ostream &out, const TrinoUnnest &unnest) {
  out << ",\"trinoUnnest\":{\"withOrdinality\":" << (unnest.withOrdinality ? "true" : "false")
      << ",\"range\":[" << unnest.origin.begin << ',' << unnest.origin.end << "],\"arguments\":[";
  for (std::size_t i = 0; i < unnest.arguments.size(); ++i) {
    if (i) out << ',';
    out << unnest.arguments[i];
  }
  out << "]}";
}

template<class Name, class WriteName>
void redshiftSuperSourceJson(std::ostream &out, const BasicRedshiftSuperSource<Name> &source,
                            WriteName writeName, const std::vector<std::size_t> *argumentTables = nullptr) {
  constexpr std::array<std::string_view, 3> kinds{"unnest", "array-path", "object-unpivot"};
  out << ",\"redshiftSuperSource\":{\"kind\":" << json(kinds.at(static_cast<std::size_t>(source.kind)))
      << ",\"input\":" << source.input << ",\"withOffset\":" << (source.withOffset ? "true" : "false");
  if (source.valueName) { out << ",\"valueName\":"; writeName(*source.valueName); }
  if (source.keyName) { out << ",\"keyName\":"; writeName(*source.keyName); }
  if (argumentTables) { out << ",\"argumentTables\":"; numbers(out, *argumentTables); }
  out << ",\"origin\":";
  range(out, source.origin);
  out << '}';
}
template<class Name, class WriteName>
void googleSqlUnnestJson(std::ostream &out, const BasicGoogleSqlUnnest<Name> &unnest, WriteName writeName) {
  out << ",\"googleSqlUnnest\":{\"expression\":" << unnest.expression
      << ",\"implicit\":" << (unnest.implicit ? "true" : "false")
      << ",\"withOffset\":" << (unnest.withOffset ? "true" : "false") << ",\"range\":";
  range(out, unnest.origin);
  if (unnest.offsetAlias) {
    out << ",\"offsetAlias\":";
    writeName(*unnest.offsetAlias);
  }
  out << '}';
}

template<class Qualified, class WriteName>
void sparkGeneratorJson(std::ostream &out, const BasicSparkGenerator<Qualified> &view, WriteName writeName) {
  out << ",\"sparkGenerator\":{\"function\":";
  writeName(view.function);
  out << ",\"kind\":" << static_cast<int>(view.kind)
      << ",\"site\":\"" << (view.site == SparkGeneratorSite::LateralView ? "lateral-view" : "table-reference") << '"'
      << ",\"outer\":" << (view.outer ? "true" : "false")
      << ",\"outerFunction\":" << (view.outerFunction ? "true" : "false") << ",\"range\":";
  range(out, view.origin);
  out << ",\"arguments\":[";
  for (std::size_t i = 0; i < view.arguments.size(); ++i) {
    if (i) out << ',';
    out << view.arguments[i];
  }
  out << "]}";
}

void firebirdProcedureSourceJson(std::ostream &out, const FirebirdProcedureSource &procedure) {
  out << ",\"firebirdProcedure\":{\"origin\":";
  range(out, procedure.origin);
  out << ",\"arguments\":[";
  for (std::size_t i = 0; i < procedure.arguments.size(); ++i) {
    if (i) out << ',';
    out << procedure.arguments[i];
  }
  out << "]}";
}

void spannerChangeReadJson(std::ostream &out, const std::shared_ptr<const SpannerChangeRead> &read) {
  if (!read) return;
  out << ",\"spannerChangeRead\":{\"stream\":" << json(read->stream)
      << ",\"streamKnown\":" << (read->streamKnown ? "true" : "false")
      << ",\"range\":";
  range(out, read->origin);
  out << ",\"arguments\":[";
  bool first = true;
  for (const auto &argument : read->arguments) {
    if (!first) out << ',';
    first = false;
    out << "{\"slot\":" << json(spannerReadArgumentName(argument.slot))
        << ",\"expression\":" << argument.expression
        << ",\"association\":" << json(argument.association) << ",\"range\":";
    range(out, argument.origin);
    out << '}';
  }
  out << "]}";
}
void sqliteJsonWalkJson(std::ostream &out, const std::optional<SqliteJsonWalk> &walk) {
  if (!walk) return;
  out << ",\"sqliteJsonWalk\":{\"function\":" << json(sqliteJsonWalkName(walk->kind))
      << ",\"explicitCall\":" << (walk->explicitCall ? "true" : "false") << ",\"arguments\":[";
  for (std::size_t i = 0; i < walk->arguments.size(); ++i) {
    if (i) out << ',';
    out << walk->arguments[i];
  }
  out << "]}";
}
void doltRevisionJson(std::ostream &out, const std::optional<DoltTableRevision> &revision) {
  if (!revision) return;
  out << ",\"doltRevision\":{\"expression\":" << revision->expression
      << ",\"range\":[" << revision->origin.begin << ',' << revision->origin.end << ']';
  if (revision->ignoredOnCte) out << ",\"ignoredOnCte\":true";
  if (revision->explicitSystemTime) out << ",\"explicitSystemTime\":true";
  out << '}';
}
template<class Name, class IndexName>
void ydbIndexViewJson(std::ostream &out, const std::optional<BasicYdbIndexView<Name>> &view,
                      IndexName indexName) {
  if (!view) return;
  out << ",\"ydbIndexView\":{\"range\":";
  range(out, view->origin);
  if (view->index) out << ",\"index\":" << json(indexName(*view->index));
  else out << ",\"primary\":true";
  out << '}';
}

void tiDbSnapshotJson(std::ostream &out, const std::optional<TiDbSnapshot> &snapshot) {
  if (!snapshot) return;
  out << ",\"tiDbSnapshot\":{\"timestamp\":" << snapshot->timestamp
      << ",\"range\":[" << snapshot->origin.begin << ',' << snapshot->origin.end << "]}";
}
void hsqlDbHistoryJson(std::ostream &out, const std::shared_ptr<const HsqlDbHistoricalRead> &history) {
  if (!history) return;
  constexpr const char *modes[]{"as-of", "from-to", "between"};
  out << ",\"hsqlDbHistory\":{\"mode\":" << json(modes[static_cast<std::size_t>(history->mode)])
      << ",\"lower\":" << history->lower << ",\"upper\":" << history->upper << ",\"range\":";
  range(out, history->origin);
  out << '}';
}
void netezzaTimeTravelJson(std::ostream &out, const std::optional<NetezzaTimeTravel> &temporal) {
  if (!temporal) return;
  constexpr const char *modes[]{"as-of", "before", "between", "from-to"};
  out << ",\"netezzaTimeTravel\":{\"mode\":" << json(modes[static_cast<std::size_t>(temporal->mode)])
      << ",\"lower\":" << temporal->lower << ",\"upper\":" << temporal->upper
      << ",\"retentionStart\":" << (temporal->retentionStart ? "true" : "false") << ",\"range\":";
  range(out, temporal->origin);
  out << '}';
}
void snowflakeTimeTravelJson(std::ostream &out, const std::optional<SnowflakeTimeTravel> &snapshot) {
  if (!snapshot) return;
  constexpr const char *kinds[]{"timestamp", "offset", "statement", "versionTag", "versionReference", "version"};
  out << ",\"snowflakeTimeTravel\":{\"kind\":" << json(kinds[static_cast<std::size_t>(snapshot->kind)])
      << ",\"before\":" << (snapshot->before ? "true" : "false") << ",\"value\":" << snapshot->value
      << ",\"range\":";
  range(out, snapshot->origin);
  out << '}';
}
void oracleFlashbackJson(std::ostream &out, const std::optional<OracleFlashback> &flashback) {
  if (!flashback) return;
  const auto unit = [](OracleFlashbackUnit value) { return value == OracleFlashbackUnit::Scn ? "SCN" : "TIMESTAMP"; };
  out << ",\"oracleFlashback\":{\"range\":[" << flashback->origin.begin << ',' << flashback->origin.end << ']';
  if (flashback->asOf) {
    const auto &point = *flashback->asOf;
    out << ",\"asOf\":{\"unit\":" << json(unit(point.unit)) << ",\"value\":" << point.value << '}';
  }
  if (flashback->versions) {
    const auto &range = *flashback->versions;
    out << ",\"versions\":{\"unit\":" << json(unit(range.unit))
        << ",\"lower\":" << range.lower << ",\"upper\":" << range.upper << '}';
  }
  out << '}';
}
void snowflakeFlattenJson(std::ostream &out, const SnowflakeFlattenSyntax &flatten) {
  out << ",\"snowflakeFlatten\":{\"input\":" << flatten.input;
  if (flatten.path) out << ",\"path\":" << flatten.path;
  if (flatten.outer) out << ",\"outer\":" << (*flatten.outer ? "true" : "false");
  if (flatten.recursive) out << ",\"recursive\":" << (*flatten.recursive ? "true" : "false");
  if (flatten.mode) {
    const auto mode = *flatten.mode;
    out << ",\"mode\":" << json(mode == SnowflakeFlattenMode::Object ? "OBJECT" :
                                  mode == SnowflakeFlattenMode::Array ? "ARRAY" : "BOTH");
  }
  out << ",\"range\":";
  range(out, flatten.origin);
  out << '}';
}
template<class Function, class Name>
void h2RowFunctionJson(std::ostream &out, const Compilation &c,
                       const std::optional<Function> &function, Name name) {
  if (!function) return;
  out << ",\"h2RowFunction\":{\"name\":" << json(h2RowFunctionName(function->kind))
      << ",\"withOrdinality\":" << (function->withOrdinality ? "true" : "false");
  if (function->rangeSchema) out << ",\"schema\":" << json(*function->rangeSchema);
  out << ",\"arguments\":[";
  bool comma = false;
  for (const auto argument : function->arguments) {
    if (comma) out << ',';
    comma = true;
    out << argument;
  }
  out << ']';
  if (!function->columns.empty()) {
    out << ",\"columns\":[";
    bool comma = false;
    for (const auto &column : function->columns) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":" << json(name(column.name)) << ",\"type\":";
      dumpTypeSpec(out, c, *column.type);
      out << '}';
    }
    out << ']';
  }
  out << ",\"origin\":";
  range(out, function->origin);
  out << '}';
}
template<class Table, class Spelling>
void postgresJsonTableJson(std::ostream &out, const Compilation &c,
                           const std::shared_ptr<const Table> &table, Spelling spelling) {
  if (!table) return;
  const auto behavior = [&](const char *name, const PostgresJsonBehavior &setting) {
    if (setting.response == PostgresJsonResponse::Unspecified) return;
    out << ",\"" << name << "\":{\"response\":" << json(postgresJsonResponses.at(std::size_t(setting.response)))
        << ",\"fallback\":" << setting.fallback << '}';
  };
  out << ",\"postgresJsonTable\":{\"document\":" << table->document
      << ",\"path\":" << json(table->path) << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(table->format)));
  if (table->pathName) out << ",\"pathName\":" << json(spelling(*table->pathName));
  behavior("onError", table->onError);
  out << ",\"argumentTables\":";
  numbers(out, table->argumentTables);
  out << ",\"passing\":[";
  bool comma = false;
  for (const auto &argument : table->passing) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(spelling(argument.declaration.name)) << ",\"format\":"
        << json(postgresJsonFormats.at(std::size_t(argument.declaration.format))) << ",\"value\":" << argument.value << '}';
  }
  out << "],\"columns\":";
  const auto columns = [&](const auto &walk, const auto &items, std::size_t depth) -> void {
    using Kind = JsonTableColumnKind;
    if (depth >= 128) throw std::length_error("PostgreSQL JSON_TABLE dump depth exceeded");
    out << '[';
    bool comma = false;
    for (const auto &column : items) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":" << json(postgresJsonColumnKinds.at(std::size_t(column.kind))) << ",\"origin\":";
      range(out, column.origin);
      if (column.name) out << ",\"name\":" << json(spelling(*column.name));
      if (column.pathName) out << ",\"pathName\":" << json(spelling(*column.pathName));
      if (column.path) out << ",\"path\":" << json(*column.path);
      if (column.kind == Kind::Path || column.kind == Kind::Exists) {
        out << ",\"type\":";
        dumpTypeSpec(out, c, column.type);
        out << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(column.format)))
            << ",\"wrapper\":" << json(postgresJsonWrappers.at(std::size_t(column.wrapper)))
            << ",\"quotes\":" << json(postgresJsonQuotes.at(std::size_t(column.quotes)));
        behavior("onEmpty", column.onEmpty);
        behavior("onError", column.onError);
      }
      if (!column.children.empty()) {
        out << ",\"columns\":";
        walk(walk, column.children, depth + 1);
      }
      out << '}';
    }
    out << ']';
  };
  columns(columns, table->columns, 0);
  out << '}';
}
template<class Spec, class WriteName>
void postgresTableFunctionJson(std::ostream &out, const Compilation &c,
                               const std::shared_ptr<const Spec> &function, WriteName writeName) {
  if (!function) return;
  out << ",\"postgresTableFunction\":{\"rowsFrom\":" << (function->rowsFrom ? "true" : "false")
      << ",\"withOrdinality\":" << (function->withOrdinality ? "true" : "false") << ",\"members\":[";
  bool memberComma = false;
  for (const auto &member : function->members) {
    if (memberComma) out << ',';
    memberComma = true;
    out << "{\"call\":" << member.call << ",\"columns\":[";
    bool columnComma = false;
    for (const auto &column : member.columns) {
      if (columnComma) out << ',';
      columnComma = true;
      out << "{\"name\":";
      writeName(column.name);
      out << ",\"type\":";
      dumpTypeSpec(out, c, column.type);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}
template<class Spec, class WriteName>
void sqlServerTableFunctionJson(std::ostream &out, const Compilation &c,
                                const std::shared_ptr<const Spec> &function, WriteName writeName) {
  if (!function) return;
  const auto builtin = sqlServerRowFunctionName(function->kind);
  out << ",\"tableFunction\":{\"kind\":" << json(builtin.empty() ? "user-defined" : std::string(builtin))
      << ",\"arguments\":";
  numbers(out, function->arguments);
  if (function->xmlReceiver) out << ",\"xmlReceiver\":" << function->xmlReceiver;
  out << ",\"columns\":[";
  bool comma = false;
  for (const auto &column : function->columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeName(column.name);
    out << ",\"type\":";
    dumpTypeSpec(out, c, column.type);
    out << ",\"path\":" << column.path << ",\"asJson\":" << (column.asJson ? "true" : "false") << '}';
  }
  out << ']';
  if (const auto &fts = function->fullText) {
    out << ",\"fullTextRowSource\":{\"relation\":[";
    for (std::size_t i = 0; i < fts->relation.size(); ++i) {
      if (i) out << ',';
      writeName(fts->relation[i]);
    }
    out << "],\"targetColumns\":[";
    for (std::size_t i = 0; i < fts->columns.size(); ++i) {
      if (i) out << ',';
      out << "{\"name\":";
      writeName(fts->columns[i].name);
      out << ",\"origin\":";
      range(out, fts->columns[i].origin);
      out << '}';
    }
    out << "],\"language\":" << (fts->language ? "true" : "false")
        << ",\"rankLimit\":" << (fts->limit ? "true" : "false");
    sqlServerFullTextJson(out, &fts->target);
    out << '}';
  }
  out << '}';
}
template<class Spec, class WriteName>
void preparedJson(std::ostream &out, const Compilation &c, const std::optional<Spec> &prepared,
                  QueryId query, WriteName writeName) {
  out << ",\"prepared\":";
  if (!prepared) {
    out << "null";
    return;
  }
  out << "{\"action\":" << int(prepared->action) << ",\"name\":";
  if (prepared->all || prepared->action == PreparedAction::ExecuteImmediate) out << "null";
  else writeName(prepared->name);
  out << ",\"source\":" << prepared->source << ",\"arguments\":";
  numbers(out, prepared->arguments);
  if (query) out << ",\"query\":" << query;
  if (prepared->all) out << ",\"all\":true";
  if (!prepared->parameterTypes.empty()) {
    out << ",\"parameterTypes\":[";
    bool comma = false;
    for (const auto &type : prepared->parameterTypes) {
      if (comma) out << ',';
      comma = true;
      dumpTypeSpec(out, c, type);
    }
    out << ']';
  }
  out << '}';
}
template<class Spec, class WriteName, class WriteQName>
void pivotJson(std::ostream &out, const std::shared_ptr<const Spec> &pivot,
               WriteName writeName, WriteQName writeQName) {
  if (!pivot) return;
  const auto optionalName = [&](const auto &name) {
    if (name) writeName(*name);
    else out << "null";
  };
  out << ",\"pivot\":{\"aggregate\":" << json(pivot->aggregate) << ",\"argument\":";
  writeQName(pivot->argument);
  out << ",\"axis\":";
  writeQName(pivot->axes);
  out << ",\"aggregateAlias\":";
  optionalName(pivot->aggregateAlias);
  out << ",\"inputAlias\":";
  optionalName(pivot->inputAlias);
  out << ",\"relationAlias\":";
  optionalName(pivot->relationAlias);
  out << ",\"buckets\":[";
  for (std::size_t i = 0; i < pivot->buckets.size(); ++i) {
    if (i) out << ',';
    const auto &values=pivot->buckets[i].values;
    if (values.size()<=1) out << "{\"value\":" << (values.empty()?0:values.front());
    else {
      out << "{\"values\":";
      numbers(out,values);
    }
    out << ",\"name\":";
    optionalName(pivot->buckets[i].name);
    out << '}';
  }
  out << "]}";
}
template<class Spec,class WriteName>
void unpivotJson(std::ostream &out,const std::shared_ptr<const Spec> &unpivot,WriteName write) {
  if (!unpivot) return;
  const auto columns=[&](const auto &list) {
    out << '[';
    for (std::size_t i=0;i<list.size();++i) {
      if (i) out << ',';
      write(list[i]);
    }
    out << ']';
  };
  out << ",\"unpivot\":{\"measures\":";
  columns(unpivot->measures);
  out << ",\"descriptors\":";
  columns(unpivot->descriptors);
  out << ",\"inputAlias\":";
  if (unpivot->inputAlias) write(*unpivot->inputAlias);
  else out << "null";
  out << ",\"relationAlias\":";
  if (unpivot->relationAlias) write(*unpivot->relationAlias);
  else out << "null";
  out << ",\"includeNulls\":";
  if (unpivot->includeNulls) out << (*unpivot->includeNulls?"true":"false");
  else out << "null";
  out << ",\"inputs\":[";
  for (std::size_t i=0;i<unpivot->inputs.size();++i) {
    if (i) out << ',';
    const auto &input=unpivot->inputs[i];
    out << "{\"columns\":";
    columns(input.columns);
    out << ",\"labels\":";
    numbers(out,input.labels);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteName>
void pragmaJson(std::ostream &out, const std::optional<Spec> &pragma, WriteName writeName) {
  if (!pragma) return;
  out << ",\"pragma\":{\"name\":";
  writeName(pragma->name);
  const auto style = pragma->style == PragmaArgumentStyle::Assignment ? "assignment" :
      pragma->style == PragmaArgumentStyle::Parenthesized ? "parenthesized" : "none";
  out << ",\"argumentStyle\":" << json(style) << ",\"argument\":" << pragma->argument << '}';
}
template<class Spec, class WriteName>
void sqliteMaintenanceJson(std::ostream &out, const std::optional<Spec> &operation, WriteName writeName) {
  if (!operation) return;
  out << ",\"sqliteMaintenance\":{\"action\":" << json(sqliteMaintenanceName(operation->action)) << ",\"target\":";
  writeName(operation->target);
  out << ",\"filename\":" << operation->filename << ",\"targetRange\":";
  range(out, operation->targetRange);
  out << '}';
}
void sqlServerStatisticsOptionsJson(std::ostream &out, const std::vector<SqlServerStatisticsOption> &options) {
  out << '[';
  bool first = true;
  for (const auto &option : options) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(sqlServerStatisticsOptionName(option.kind)) << ",\"origin\":";
    range(out, option.origin);
    if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
      out << ",\"size\":" << sample->size << ",\"unit\":" << json(sample->percent ? "PERCENT" : "ROWS");
    } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
      out << ",\"partitions\":[";
      bool firstRange = true;
      for (const auto &[begin, end] : *partitions) {
        if (!firstRange) out << ',';
        firstRange = false;
        out << '[' << begin;
        if (end) out << ',' << *end;
        out << ']';
      }
      out << ']';
    } else if (const auto *value = std::get_if<bool>(&option.value)) {
      out << ",\"value\":" << (*value ? "true" : "false");
    } else if (const auto *value = std::get_if<std::uint64_t>(&option.value)) {
      out << ",\"value\":" << *value;
    }
    out << '}';
  }
  out << ']';
}
template<class Spec, class WriteNames>
void sqlServerStatisticsJson(std::ostream &out, const std::optional<Spec> &statistics, WriteNames names) {
  if (!statistics) return;
  out << ",\"sqlServerUpdateStatistics\":{\"table\":";
  names(statistics->table);
  out << ",\"statistics\":";
  names(statistics->statistics);
  out << ",\"parenthesized\":" << (statistics->parenthesized ? "true" : "false") << ",\"options\":";
  sqlServerStatisticsOptionsJson(out, statistics->options);
  out << ",\"tableOrigin\":";
  range(out, statistics->tableOrigin);
  out << '}';
}
template<class Spec, class Target, class WriteNames, class WriteName>
void sqlServerStatisticsDdlJson(std::ostream &out, const std::optional<Spec> &create,
                                const std::vector<Target> &drop, WriteNames writeNames, WriteName writeName) {
  if (create) {
    out << ",\"sqlServerCreateStatistics\":{\"name\":";
    writeName(create->name);
    out << ",\"table\":";
    writeNames(create->table);
    out << ",\"columns\":";
    writeNames(create->columns);
    out << ",\"filter\":" << create->filter << ",\"options\":";
    sqlServerStatisticsOptionsJson(out, create->options);
    out << '}';
  }
  if (!drop.empty()) {
    out << ",\"sqlServerDropStatistics\":[";
    bool first = true;
    for (const auto &target : drop) {
      if (!first) out << ',';
      first = false;
      out << "{\"table\":";
      writeNames(target.table);
      out << ",\"name\":";
      writeName(target.name);
      out << ",\"range\":";
      range(out, target.origin);
      out << '}';
    }
    out << ']';
  }
}
template<class Spec, class WriteName, class WritePart>
void postgresStatisticsJson(std::ostream &out, const std::optional<Spec> &statistics,
                           WriteName writeName, WritePart writePart) {
  if (!statistics) return;
  constexpr std::string_view actions[] = {"create", "target", "rename", "schema", "owner", "drop"};
  out << ",\"postgresStatistics\":{\"action\":" << json(actions[static_cast<std::size_t>(statistics->action)])
      << ",\"names\":[";
  bool first = true;
  for (const auto &name : statistics->names) {
    if (!first) out << ',';
    first = false;
    writeName(name);
  }
  out << "],\"kinds\":[";
  first = true;
  for (const auto kind : statistics->kinds) {
    if (!first) out << ',';
    first = false;
    out << json(postgresStatisticsKindName(kind));
  }
  out << "],\"elements\":[";
  first = true;
  for (const auto &element : statistics->elements) {
    if (!first) out << ',';
    first = false;
    out << "{\"expression\":" << element.expression << ",\"parenthesized\":"
        << (element.parenthesized ? "true" : "false") << ",\"origin\":";
    range(out, element.origin);
    out << '}';
  }
  out << "],\"newName\":";
  writePart(statistics->newName);
  out << ",\"relationAlias\":";
  writePart(statistics->relationAlias);
  out << ",\"owner\":";
  writePart(statistics->owner.name);
  out << ",\"ownerKind\":" << json(rowPolicyRoleName(statistics->owner.kind));
  out << ",\"target\":";
  if (statistics->target) out << *statistics->target;
  else out << "null";
  out << ",\"ifExists\":" << (statistics->ifExists ? "true" : "false")
      << ",\"ifNotExists\":" << (statistics->ifNotExists ? "true" : "false")
      << ",\"dropBehavior\":" << int(statistics->dropBehavior) << '}';
}
template<class Spec, class WriteName>
void rowPolicyJson(std::ostream &out, const std::shared_ptr<const Spec> &spec,
                    ExprId usingPredicate, WriteName writeName) {
  if (!spec) return;
  out << ",\"rowPolicy\":{\"action\":" << json(spec->action == RowPolicyAction::Create ? "CREATE" :
        spec->action == RowPolicyAction::Drop ? "DROP" :
        spec->action == RowPolicyAction::Rename ? "RENAME" : "ALTER") << ",\"name\":";
  writeName(spec->name);
  if (spec->newName) {
    out << ",\"newName\":";
    writeName(*spec->newName);
  }
  if (spec->behavior)
    out << ",\"behavior\":" << json(*spec->behavior == RowPolicyBehavior::Permissive ? "PERMISSIVE" : "RESTRICTIVE");
  if (spec->command) out << ",\"command\":" << json(rowPolicyCommandName(*spec->command));
  out << ",\"ifExists\":" << (spec->ifExists ? "true" : "false");
  if (spec->dropBehavior != DropBehavior::Default)
    out << ",\"dropBehavior\":" << json(spec->dropBehavior == DropBehavior::Cascade ? "CASCADE" : "RESTRICT");
  out << ",\"using\":" << usingPredicate << ",\"check\":" << spec->check << ",\"roles\":[";
  bool comma = false;
  for (const auto &role : spec->roles) {
    if (comma) out << ',';
    comma = true;
    if (role.name) {
      out << "{\"name\":";
      writeName(*role.name);
    } else {
      out << "{\"keyword\":" << json(rowPolicyRoleName(role.kind));
    }
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames, class WriteName>
void tableLockJson(std::ostream &out, const std::shared_ptr<const Spec> &lock,
                   WriteNames writeNames, WriteName writeName) {
  if (!lock) return;
  out << ",\"tableLock\":{\"mode\":";
  if (lock->mode) out << json(tableLockModeName(*lock->mode));
  else out << "null";
  out << ",\"nowait\":" << (lock->nowait ? "true" : "false");
  if (lock->waitSeconds) out << ",\"waitSeconds\":" << *lock->waitSeconds;
  if (lock->decimalWaitSeconds) out << ",\"decimalWaitSeconds\":" << json(*lock->decimalWaitSeconds);
  out << ",\"targets\":[";
  bool comma = false;
  for (const auto &target : lock->targets) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeNames(target.name);
    if (target.alias) {
      out << ",\"alias\":";
      writeName(*target.alias);
    }
    if (target.sessionMode)
      out << ",\"sessionMode\":" << json(tableLockModeName(*target.sessionMode));
    out << ",\"inheritance\":" << json(target.inheritance == TableInheritance::Only ? "only" :
        target.inheritance == TableInheritance::IncludeDescendants ? "include descendants" : "default");
    if (target.partition) {
      out << (target.subpartition ? ",\"subpartition\":" : ",\"partition\":");
      writeName(*target.partition);
    }
    out << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void vacuumJson(std::ostream &out, const std::shared_ptr<const Spec> &vacuum, WriteNames writer) {
  if (!vacuum) return;
  out << ",\"vacuum\":{\"options\":[";
  for (std::size_t i = 0; i < vacuum->options.size(); ++i) {
    if (i) out << ',';
    const auto &option = vacuum->options[i];
    out << "{\"name\":" << json(vacuumOptionName(option.kind)) << ",\"value\":";
    if (const auto boolean = std::get_if<bool>(&option.argument)) out << (*boolean ? "true" : "false");
    else if (const auto workers = std::get_if<int>(&option.argument)) out << *workers;
    else if (const auto mode = std::get_if<VacuumIndexCleanup>(&option.argument)) out << json(vacuumIndexCleanupName(*mode));
    else out << "null";
    out << '}';
  }
  out << "],\"targets\":[";
  for (std::size_t i = 0; i < vacuum->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = vacuum->targets[i];
    out << "{\"name\":";
    writer(target.name);
    out << ",\"columns\":";
    writer(target.columns);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void packageJson(std::ostream &out,const Compilation &c,
                 const std::shared_ptr<const Spec> &package,WriteNames writer) {
  if(!package)return;
  using Kind=PackageDeclarationKind;
  out<<",\"package\":{\"name\":";
  writer(package->name);
  out<<",\"drop\":"<<(package->drop?"true":"false")
     <<",\"bodyOnly\":"<<(package->bodyOnly?"true":"false")
     <<",\"replace\":"<<(package->replace?"true":"false")
     <<",\"edition\":"<<json(package->edition==PackageEdition::Editionable?"EDITIONABLE":
          package->edition==PackageEdition::NonEditionable?"NONEDITIONABLE":"default")
     <<",\"authid\":"<<json(package->auth==PackageAuth::Definer?"DEFINER":
          package->auth==PackageAuth::CurrentUser?"CURRENT_USER":"default");
  if(package->endName) {
    out<<",\"endName\":";
    writer(decltype(package->name){*package->endName});
  }
  if (!package->edbRestrictions.empty()) {
    out << ",\"edbRestrictions\":[";
    bool comma = false;
    for (const auto &pragma : package->edbRestrictions) {
      if (comma) out << ',';
      comma = true;
      out << "{\"routine\":";
      writer(decltype(package->name){pragma.routine});
      out << ",\"flags\":";
      strings(out, pragma.flags);
      out << ",\"range\":";
      range(out, pragma.origin);
      out << '}';
    }
    out << ']';
  }
  out<<",\"declarations\":[";
  bool first=true;
  for(const auto &declaration:package->declarations) {
    if(!first)out<<',';
    first=false;
    const auto kind=declaration.kind;
    out<<"{\"kind\":"<<json(kind==Kind::Procedure?"procedure":kind==Kind::Function?"function":
        kind==Kind::Variable?"variable":kind==Kind::Constant?"constant":kind==Kind::RecordType?"record-type":
        kind==Kind::RefCursorType?"ref-cursor-type":"exception")
       <<",\"name\":";
    writer(decltype(package->name){declaration.name});
    out<<",\"type\":";
    if(kind==Kind::Procedure || kind==Kind::Exception || kind==Kind::RecordType || kind==Kind::RefCursorType)
      out<<"null";
    else dumpTypeSpec(out,c,declaration.type);
    if (kind == Kind::RecordType) {
      out << ",\"fields\":[";
      bool fieldComma = false;
      for (const auto &field : declaration.recordFields) {
        if (std::exchange(fieldComma, true)) out << ',';
        out << "{\"name\":";
        writer(decltype(package->name){field.name});
        out << ",\"type\":";
        dumpTypeSpec(out, c, field.type);
        out << ",\"notNull\":" << (field.notNull ? "true" : "false") << ",\"initializer\":" << field.initializer
            << ",\"origin\":";
        range(out, field.origin);
        out << '}';
      }
      out << ']';
    }
    if (declaration.cursorResult) {
      out << ",\"cursorResult\":";
      dumpTypeSpec(out, c, *declaration.cursorResult);
    }
    if (declaration.oracleSqlMacro) {
      out << ",\"oracleSqlMacro\":" << json(declaration.oracleSqlMacro->kind == OracleSqlMacroKind::Table ? "table" : "scalar");
      out << ",\"oracleSqlMacroOrigin\":";
      range(out, declaration.oracleSqlMacro->origin);
    }
    out<<",\"initializer\":"<<declaration.initializer<<",\"deterministic\":"
       <<(declaration.deterministic?"true":"false")<<",\"parameters\":[";
    bool firstParameter=true;
    for(const auto &parameter:declaration.parameters) {
      if(!firstParameter)out<<',';
      firstParameter=false;
      out<<"{\"name\":";
      writer(decltype(package->name){parameter.name});
      out<<",\"mode\":"<<json(parameter.mode==ParameterMode::In?"IN":
          parameter.mode==ParameterMode::InOut?"IN OUT":"OUT")
         <<",\"noCopy\":"<<(parameter.noCopy?"true":"false")
         <<",\"default\":"<<parameter.defaultValue<<",\"type\":";
      dumpTypeSpec(out,c,parameter.type);
      out<<'}';
    }
    out<<"]}";
  }
  out<<"]}";
}
template<class Spec, class WriteNames>
void triggerJson(std::ostream &out, const std::shared_ptr<const Spec> &trigger, WriteNames writer) {
  if (!trigger) return;
  out << ",\"trigger\":{\"name\":";
  writer(trigger->name);
  out << ",\"drop\":" << (trigger->drop ? "true" : "false")
      << ",\"temporary\":" << (trigger->temporary ? "true" : "false")
      << ",\"ifGuard\":" << (trigger->ifGuard ? "true" : "false");
  if (!trigger->drop) {
    out << ",\"timing\":" << json(triggerTimingName(trigger->timing))
        << ",\"event\":" << json(triggerEventName(trigger->event))
        << ",\"explicitRow\":" << (trigger->explicitRow ? "true" : "false")
        << ",\"compound\":" << (trigger->compound ? "true" : "false") << ",\"target\":";
    writer(trigger->target);
    if(trigger->definer) {
      out << ",\"definer\":{\"currentUser\":" << (trigger->definer->currentUser?"true":"false")
          << ",\"user\":" << json(trigger->definer->user)
          << ",\"host\":" << json(trigger->definer->host) << '}';
    }
    if(trigger->relativeTrigger) {
      out << ",\"order\":" << json(trigger->order==TriggerOrder::Follows?"FOLLOWS":"PRECEDES")
          << ",\"relativeTrigger\":";
      const decltype(trigger->updateColumns) relative{*trigger->relativeTrigger};
      writer(relative);
    }
    out << ",\"updateColumns\":";
    writer(trigger->updateColumns);
    out << ",\"when\":" << trigger->when << ",\"body\":[";
    for (std::size_t i = 0; i < trigger->body.size(); ++i) {
      if (i) out << ',';
      out << trigger->body[i];
    }
    out << ']';
  }
  if (const auto &native = trigger->derby) {
    out << ",\"derby\":{\"explicitStatement\":" << (native->explicitStatement ? "true" : "false")
        << ",\"db2SqlMode\":" << (native->db2SqlMode ? "true" : "false") << ",\"transitions\":[";
    bool comma = false;
    for (const auto &transition : native->transitions) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":";
      writer(decltype(trigger->updateColumns){transition.name});
      out << ",\"old\":" << (transition.oldValue ? "true" : "false")
          << ",\"table\":" << (transition.table ? "true" : "false") << ",\"range\":";
      range(out, transition.origin);
      out << '}';
    }
    out << "]}";
  }
  if (trigger->postgres) {
    const auto &native = *trigger->postgres;
    if (trigger->drop) {
      out << ",\"target\":";
      writer(trigger->target);
    }
    out << ",\"postgres\":{\"constraint\":" << (native.constraint ? "true" : "false")
        << ",\"replace\":" << (native.replace ? "true" : "false")
        << ",\"useProcedureKeyword\":" << (native.useProcedureKeyword ? "true" : "false")
        << ",\"events\":[";
    for (std::size_t i = 0; i < native.events.size(); ++i) {
      if (i) out << ',';
      out << json(triggerEventName(native.events[i]));
    }
    out << "],\"function\":";
    writer(native.function);
    out << ",\"referencedTable\":";
    writer(native.referencedTable);
    out << ",\"arguments\":";
    strings(out, native.arguments);
    if (native.deferrable) out << ",\"deferrable\":" << (*native.deferrable ? "true" : "false");
    if (native.initiallyDeferred) out << ",\"initiallyDeferred\":" << (*native.initiallyDeferred ? "true" : "false");
    if (native.cascade) out << ",\"cascade\":" << (*native.cascade ? "true" : "false");
    out << ",\"transitionTables\":[";
    bool comma = false;
    for (const auto &table : native.transitionTables) {
      if (comma) out << ',';
      comma = true;
      out << "{\"oldRow\":" << (table.oldRow ? "true" : "false") << ",\"name\":";
      const decltype(trigger->updateColumns) names{table.name};
      writer(names);
      out << '}';
    }
    out << "]}";
  }
  out << '}';
}
template<class Spec, class WriteNames>
void copyJson(std::ostream &out, const std::shared_ptr<const Spec> &copy, WriteNames writer) {
  if (!copy) return;
  out << ",\"copy\":{\"direction\":" << json(copy->direction == CopyDirection::From ? "from" : "to")
      << ",\"stream\":" << json(copy->direction == CopyDirection::From ? "stdin" : "stdout")
      << ",\"columns\":";
  writer(copy->columns);
  if (copy->format) out << ",\"format\":" << json(copyFormatName(*copy->format));
  if (copy->header) out << ",\"header\":" << json(copyHeaderName(*copy->header));
  if (copy->freeze) out << ",\"freeze\":" << (*copy->freeze ? "true" : "false");
  if (copy->forceArray) out << ",\"forceArray\":" << (*copy->forceArray ? "true" : "false");
  const auto option = [&](std::string_view key, const std::optional<std::string> &value) {
    if (value) out << ',' << json(key) << ':' << json(*value);
  };
  option("delimiter", copy->delimiter);
  option("nullMarker", copy->nullMarker);
  option("quote", copy->quote);
  option("escape", copy->escape);
  option("encoding", copy->encoding);
  if (copy->forceQuoteAll) out << ",\"forceQuoteAll\":true";
  out << ",\"forceQuote\":"; writer(copy->forceQuote);
  out << ",\"forceNotNull\":"; writer(copy->forceNotNull);
  out << ",\"forceNull\":"; writer(copy->forceNull);
  out << '}';
}
template <class Name, class WriteName>
void sqlServerBulkInsertJson(std::ostream &out, const std::shared_ptr<const BasicSqlServerBulkInsert<Name>> &bulk,
                             WriteName writeName) {
  if (!bulk) return;
  constexpr const char *formats[] = {"text", "csv", "parquet"};
  constexpr const char *locations[] = {"serverPath", "storageUri", "externalDataSource"};
  out << ",\"sqlServerBulkInsert\":{\"format\":" << json(formats[static_cast<std::size_t>(bulk->format)])
      << ",\"sourceKind\":" << json(locations[static_cast<std::size_t>(bulk->sourceKind)])
      << ",\"sourceLocation\":\"[redacted]\",\"sourceRange\":";
  range(out, bulk->sourceLocation);
  out << ",\"options\":[";
  bool comma = false;
  for (const auto &option : bulk->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(sqlServerBulkOptionName(option.kind))
        << ",\"ignored\":" << (option.ignored ? "true" : "false") << ",\"value\":";
    std::visit([&](const auto &value) {
      using Value = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<Value, bool>) out << (value ? "true" : "false");
      else if constexpr (std::is_same_v<Value, std::uint64_t>) out << value;
      else if constexpr (std::is_same_v<Value, std::string>) out << json(value);
      else if constexpr (std::is_same_v<Value, SqlServerBulkFormat>) out << json(formats[static_cast<std::size_t>(value)]);
      else if constexpr (std::is_same_v<Value, SourceRange>) {
        out << "{\"location\":\"[redacted]\",\"range\":";
        range(out, value);
        out << '}';
      } else {
        out << '[';
        bool next = false;
        for (const auto &order : value) {
          if (next) out << ',';
          next = true;
          out << "{\"column\":";
          writeName(order.column);
          out << ",\"descending\":" << (order.descending ? "true" : "false") << '}';
        }
        out << ']';
      }
    }, option.value);
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template <class Name, class WriteName>
void fabricCopyJson(std::ostream &out, const std::shared_ptr<const BasicFabricCopy<Name>> &copy, WriteName writeName) {
  if (!copy) return;
  constexpr const char *formats[] = {"csv", "jsonl", "parquet"};
  constexpr const char *locations[] = {"azureBlob", "azureDataLake", "oneLake"};
  constexpr const char *authentication[] = {"sharedAccessSignature", "storageAccountKey", "workspaceIdentity"};
  out << ",\"fabricCopy\":{\"format\":" << json(formats[static_cast<std::size_t>(copy->format)])
      << ",\"sources\":[";
  bool comma = false;
  for (const auto &source : copy->sources) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(locations[static_cast<std::size_t>(source.kind)])
        << ",\"location\":\"[redacted]\",\"range\":";
    range(out, source.origin);
    out << '}';
  }
  out << "],\"mapping\":[";
  comma = false;
  for (const auto &column : copy->columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"target\":";
    writeName(column.target);
    if (column.defaultValue) out << ",\"defaultExpression\":" << column.defaultValue;
    if (const auto *ordinal = std::get_if<std::uint64_t>(&column.sourceField)) out << ",\"sourceField\":" << *ordinal;
    if (const auto *path = std::get_if<std::string>(&column.sourceField)) out << ",\"jsonPath\":" << json(*path);
    out << ",\"range\":";
    range(out, column.origin);
    out << '}';
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &option : copy->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(fabricCopyOptionName(option.kind)) << ",\"value\":";
    if (const auto *format = std::get_if<FabricCopyFormat>(&option.value)) out << json(formats[static_cast<std::size_t>(*format)]);
    else if (const auto *auth = std::get_if<FabricCopyAuthentication>(&option.value))
      out << json(authentication[static_cast<std::size_t>(*auth)]);
    else if (const auto *text = std::get_if<std::string>(&option.value)) out << json(*text);
    else if (const auto *number = std::get_if<std::uint64_t>(&option.value)) out << *number;
    else if (const auto *flag = std::get_if<bool>(&option.value)) out << (*flag ? "true" : "false");
    else out << json("[redacted]");
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}

void mySqlAccountJson(std::ostream &out, const RoleAccount &account) {
  out << "{\"name\":" << json(account.name) << ",\"host\":";
  if (account.host) out << json(*account.host);
  else out << "null";
  if (account.currentUser) out << ",\"currentUser\":true";
  out << ",\"range\":";
  range(out, account.range);
  out << '}';
}
void mySqlAccountsJson(std::ostream &out, const std::vector<RoleAccount> &accounts) {
  out << '[';
  bool comma = false;
  for (const auto &account : accounts) {
    if (comma) out << ',';
    comma = true;
    mySqlAccountJson(out, account);
  }
  out << ']';
}
void mySqlAccountManagementJson(std::ostream &out, const std::shared_ptr<const MySqlAccountManagement> &command) {
  if (!command) return;
  const auto authentication = [&](const MySqlAuthentication &value) {
    out << "{\"method\":" << int(value.method);
    if (value.plugin) out << ",\"plugin\":" << json(*value.plugin);
    if (value.credential) out << ",\"credential\":\"[redacted]\"";
    if (value.priorPassword) out << ",\"priorPassword\":\"[redacted]\"";
    if (value.retainPassword) out << ",\"retainPassword\":true";
    out << ",\"range\":";
    range(out, value.origin);
    out << '}';
  };
  out << ",\"mySqlAccount\":{\"action\":" << int(command->action)
      << ",\"guarded\":" << (command->guarded ? "true" : "false");
  if (command->explicitPasswordAccount) out << ",\"explicitPasswordAccount\":true";
  out << ",\"targets\":[";
  for (std::size_t i = 0; i < command->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = command->targets[i];
    out << "{\"account\":";
    mySqlAccountJson(out, target.account);
    if (target.currentSessionFunction) out << ",\"currentSessionFunction\":true";
    if (target.renameTo) {
      out << ",\"renameTo\":";
      mySqlAccountJson(out, *target.renameTo);
    }
    out << ",\"authentication\":[";
    for (std::size_t factor = 0; factor < target.authentication.size(); ++factor) {
      if (factor) out << ',';
      authentication(target.authentication[factor]);
    }
    out << ']';
    if (target.initialAuthentication) {
      out << ",\"initialAuthentication\":";
      authentication(*target.initialAuthentication);
    }
    if (!target.factorChanges.empty()) {
      out << ",\"factorChanges\":[";
      for (std::size_t j = 0; j < target.factorChanges.size(); ++j) {
        if (j) out << ',';
        const auto &factor = target.factorChanges[j];
        out << "{\"action\":" << int(factor.action) << ",\"factor\":" << factor.factor;
        if (factor.authentication) {
          out << ",\"authentication\":";
          authentication(*factor.authentication);
        }
        if (factor.challengeResponse) out << ",\"challengeResponse\":\"[redacted]\"";
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
  if (command->defaultRoleMode) {
    out << ",\"defaultRoleMode\":" << int(*command->defaultRoleMode) << ",\"defaultRoles\":";
    mySqlAccountsJson(out, command->defaultRoles);
  }
  out << ",\"tls\":[";
  for (std::size_t i = 0; i < command->tls.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->tls[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"value\":" << json(rule.value) << '}';
  }
  out << "],\"resources\":[";
  for (std::size_t i = 0; i < command->resources.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->resources[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"count\":" << rule.count << '}';
  }
  out << "],\"passwordPolicy\":[";
  for (std::size_t i = 0; i < command->passwordPolicy.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->passwordPolicy[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"value\":" << int(rule.value);
    if (rule.value == MySqlPolicyValue::Count) out << ",\"count\":" << rule.count;
    out << '}';
  }
  out << ']';
  if (command->comment) out << ",\"hasComment\":true";
  if (command->attribute) out << ",\"hasAttribute\":true";
  out << '}';
}
void mySqlReplicationJson(std::ostream &out, const std::shared_ptr<const MySqlReplication> &command) {
  if (!command) return;
  out << ",\"mySqlReplication\":{\"action\":" << int(command->action)
      << ",\"head\":" << json(mySqlReplicationHead(*command));
  if (command->channel) out << ",\"channel\":" << json(*command->channel);
  if (command->logFile) out << ",\"logFile\":" << json(*command->logFile);
  if (command->gtidSet) out << ",\"gtidSet\":" << json(*command->gtidSet);
  if (command->ioThread) out << ",\"ioThread\":true";
  if (command->sqlThread) out << ",\"sqlThread\":true";
  if (command->until != MySqlReplicationStopAt::None) out << ",\"until\":" << int(command->until);
  out << ",\"resets\":[";
  for (std::size_t i = 0; i < command->resets.size(); ++i) {
    if (i) out << ',';
    const auto &entry = command->resets[i];
    out << "{\"spelling\":" << json(mySqlReplicationResetSpelling(entry));
    if (entry.all) out << ",\"all\":true";
    if (entry.channel) out << ",\"channel\":" << json(*entry.channel);
    if (entry.nextLogIndex) out << ",\"nextLogIndex\":" << *entry.nextLogIndex;
    out << '}';
  }
  out << "],\"options\":[";
  for (std::size_t i = 0; i < command->options.size(); ++i) {
    if (i) out << ',';
    const auto &entry = command->options[i];
    out << "{\"name\":" << json(mySqlReplicationOptionSpelling(entry)) << ",\"value\":";
    if (mySqlReplicationOptionSecret(entry)) out << "\"[redacted]\"";
    else if (const auto *value = std::get_if<std::string>(&entry.value)) out << json(*value);
    else if (const auto *value = std::get_if<std::uint64_t>(&entry.value)) out << *value;
    else if (const auto *account = std::get_if<RoleAccount>(&entry.value)) mySqlAccountJson(out, *account);
    else if (const auto *ids = std::get_if<std::vector<std::uint64_t>>(&entry.value)) numbers(out, *ids);
    else out << "null";
    out << ",\"range\":";
    range(out, entry.origin);
    out << '}';
  }
  out << "]}";
}
void roleJson(std::ostream &out, const std::optional<RoleControl> &role) {
  out << ",\"role\":";
  if (!role) {
    out << "null";
    return;
  }
  out << "{\"scope\":" << int(role->scope) << ",\"mode\":" << int(role->mode) << ",\"roles\":";
  mySqlAccountsJson(out, role->roles);
  out << ",\"recipients\":";
  mySqlAccountsJson(out, role->recipients);
  out << '}';
}
template <class Spec, class WriteNames>
void mySqlPrivilegeJson(std::ostream &out, const std::shared_ptr<const Spec> &grant, WriteNames writeNames) {
  if (!grant) return;
  out << ",\"mySqlPrivilege\":{\"form\":" << int(grant->form);
  if (grant->form == MySqlPrivilegeForm::Objects) {
    out << ",\"scope\":" << int(grant->scope) << ",\"target\":";
    writeNames(grant->target);
    out << ",\"targetRange\":";
    range(out, grant->targetOrigin);
    out << ",\"items\":[";
    bool comma = false;
    for (const auto &item : grant->items) {
      if (comma) out << ',';
      comma = true;
      out << "{\"privilege\":" << json(item.privilege) << ",\"range\":";
      range(out, item.origin);
      out << ",\"columns\":";
      writeNames(item.columns);
      out << '}';
    }
    out << ']';
  } else if (grant->form == MySqlPrivilegeForm::Roles) {
    out << ",\"roles\":";
    mySqlAccountsJson(out, grant->roles);
  } else if (grant->proxyTarget) {
    out << ",\"proxyTarget\":";
    mySqlAccountJson(out, *grant->proxyTarget);
  }
  out << ",\"grantees\":";
  mySqlAccountsJson(out, grant->grantees);
  if (grant->grantor) {
    out << ",\"grantor\":";
    mySqlAccountJson(out, *grant->grantor);
  }
  if (grant->grantorRoleMode) {
    out << ",\"grantorRoleMode\":" << int(*grant->grantorRoleMode) << ",\"grantorRoles\":";
    mySqlAccountsJson(out, grant->grantorRoles);
  }
  if (grant->grantOption) out << ",\"grantOption\":true";
  if (grant->adminOption) out << ",\"adminOption\":true";
  if (grant->ifExists) out << ",\"ifExists\":true";
  if (grant->ignoreUnknownUser) out << ",\"ignoreUnknownUser\":true";
  out << '}';
}
template<class Spec, class WriteNames>
void sqlServerPermissionJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
    WriteNames writeNames) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->targetColumns)>;
  out << ",\"sqlServerPermission\":{\"securable\":" << json(sqlServerSecurableName(command->securable))
      << ",\"explicitSecurable\":" << (command->explicitSecurable ? "true" : "false") << ",\"target\":";
  writeNames(command->target);
  if (!command->target.empty()) {
    out << ",\"targetRange\":";
    range(out, command->targetOrigin);
  }
  if (!command->targetColumns.empty()) {
    out << ",\"targetColumns\":";
    writeNames(command->targetColumns);
  }
  out << ",\"permissions\":[";
  bool comma = false;
  for (const auto &permission : command->permissions) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(permission.name) << ",\"range\":";
    range(out, permission.origin);
    out << ",\"columns\":";
    writeNames(permission.columns);
    out << '}';
  }
  out << "],\"principals\":[";
  comma = false;
  for (const auto &principal : command->principals) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(principal.kind) << ",\"range\":";
    range(out, principal.origin);
    if (principal.name) {
      out << ",\"name\":";
      writeNames(Names{*principal.name});
    }
    out << '}';
  }
  out << ']';
  if (command->asPrincipal) {
    out << ",\"asPrincipal\":";
    writeNames(Names{*command->asPrincipal});
  }
  if (command->grantOption) out << ",\"grantOption\":true";
  if (command->grantOptionFor) out << ",\"grantOptionFor\":true";
  if (command->cascade) out << ",\"cascade\":true";
  if (command->revokeTo) out << ",\"revokeTo\":true";
  out << '}';
}
template<class Name, class WriteName>
void couchbaseSourceJson(std::ostream &out, const std::optional<BasicCouchbaseSource<Name>> &source,
                         WriteName writeName) {
  if (!source) return;
  constexpr const char *kinds[]{"keyspace", "expression", "unnest"};
  out << ",\"couchbaseSource\":{\"kind\":" << json(kinds[static_cast<std::size_t>(source->kind)]);
  if (source->nameSpace) {
    out << ",\"namespace\":";
    writeName(*source->nameSpace);
  }
  if (source->expression) out << ",\"expression\":" << source->expression;
  if (source->keys) out << ",\"useKeys\":" << source->keys;
  if (source->primaryKeysKeyword) out << ",\"primaryKeysKeyword\":true";
  if (source->indexes) {
    out << ",\"useIndexes\":[";
    bool first = true;
    for (const auto &hint : *source->indexes) {
      if (!first) out << ',';
      first = false;
      out << "{\"engine\":" << json(hint.engine == CouchbaseIndexEngine::Fts ? "fts" : "gsi");
      if (hint.engine != CouchbaseIndexEngine::ImplicitGsi) out << ",\"explicitUsing\":true";
      if (hint.name) {
        out << ",\"name\":";
        writeName(*hint.name);
      }
      out << ",\"range\":";
      range(out, hint.origin);
      out << '}';
    }
    out << ']';
  }
  if (source->flatten) out << ",\"flatten\":true";
  out << ",\"range\":";
  range(out, source->origin);
  out << '}';
}

template<class Name, class WriteName>
void couchbaseBindingsJson(std::ostream &out, const std::vector<BasicCouchbaseBinding<Name>> &bindings,
                           WriteName writeName) {
  if (bindings.empty()) return;
  constexpr const char *kinds[]{"let", "groupKey", "groupRows", "letting", "iterationItem", "iterationPosition"};
  out << ",\"couchbaseBindings\":[";
  bool first = true;
  for (const auto &binding : bindings) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(binding.kind)]) << ",\"name\":";
    writeName(binding.name);
    if (binding.value) out << ",\"value\":" << binding.value;
    out << ",\"range\":";
    range(out, binding.origin);
    out << '}';
  }
  out << ']';
}

void couchbaseUpdateJson(std::ostream &out, const std::vector<CouchbaseUpdateTerm> &terms) {
  if (terms.empty()) return;
  constexpr const char *kinds[]{"set", "unset", "setExpiration"};
  out << ",\"couchbaseUpdates\":[";
  bool first = true;
  for (const auto &term : terms) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(term.kind)]) << ",\"target\":" << term.target;
    if (term.value) out << ",\"value\":" << term.value;
    if (term.when) out << ",\"when\":" << term.when;
    if (!term.iterators.empty()) {
      out << ",\"iterators\":[";
      bool firstIterator = true;
      for (const auto &iterator : term.iterators) {
        if (!firstIterator) out << ',';
        firstIterator = false;
        out << "{\"item\":" << iterator.item << ",\"input\":" << iterator.input;
        if (iterator.position) out << ",\"position\":" << *iterator.position;
        if (iterator.within) out << ",\"within\":true";
        if (iterator.startsGroup) out << ",\"startsGroup\":true";
        out << ",\"range\":";
        range(out, iterator.origin);
        out << '}';
      }
      out << ']';
    }
    out << ",\"range\":";
    range(out, term.origin);
    out << '}';
  }
  out << ']';
}

void vitessTargetJson(std::ostream &out, const VitessRoutingTarget &target, const char *field = "vitessTarget") {
  constexpr const char *kinds[]{"default", "shard", "keyspaceId", "keyRange"};
  constexpr const char *tablets[]{"default", "unknown", "primary", "replica", "rdonly", "spare",
                                   "experimental", "backup", "restore", "drained"};
  out << ',' << json(field) << ":{\"written\":" << json(target.written)
      << ",\"keyspace\":" << json(target.keyspace)
      << ",\"destination\":" << json(kinds[static_cast<std::size_t>(target.destination)])
      << ",\"tablet\":" << json(tablets[static_cast<std::size_t>(target.tablet)]);
  if (target.destination == VitessDestination::Shard) out << ",\"shard\":" << json(target.shard);
  if (target.destination == VitessDestination::KeyspaceId) out << ",\"keyspaceId\":" << json(target.keyspaceId);
  if (target.destination == VitessDestination::KeyRange)
    out << ",\"start\":" << json(target.low) << ",\"end\":" << json(target.high);
  if (target.tabletCell)
    out << ",\"tabletCell\":" << json(*target.tabletCell) << ",\"tabletUid\":" << target.tabletUid;
  out << ",\"range\":";
  range(out, target.origin);
  out << '}';
}

template<class Command, class WriteNames>
void vitessShowJson(std::ostream &out, const Command &show, WriteNames names) {
  out << ",\"vitessShow\":{\"command\":" << json(vitessShowName(show.kind));
  if (!show.table.empty()) {
    out << ",\"table\":";
    names(show.table);
  }
  if (show.route) vitessTargetJson(out, *show.route, "route");
  if (show.migrationId) out << ",\"migrationId\":" << json(*show.migrationId);
  if (show.pattern) out << ",\"pattern\":" << show.pattern;
  if (show.filter) out << ",\"filter\":" << show.filter;
  if (show.filterIgnored) out << ",\"filterIgnored\":true";
  out << ",\"range\":";
  range(out, show.origin);
  out << '}';
}

void vitessSequenceJson(std::ostream &out, const VitessSequenceRead &read) {
  constexpr const char *caching[]{"default", "cache", "no-cache"};
  out << ",\"vitessSequence\":{\"count\":" << read.count
      << ",\"cache\":" << json(caching[static_cast<std::size_t>(read.cache)])
      << ",\"implicitCount\":" << (read.implicitCount ? "true" : "false")
      << ",\"forSpelling\":" << (read.forSpelling ? "true" : "false") << ",\"range\":";
  range(out, read.origin);
  out << '}';
}

void vitessExplainJson(std::ostream &out, const VitessExplain &explain, QueryId source) {
  out << ",\"vitessExplain\":{\"mode\":" << json(vitessExplainName(explain.mode))
      << ",\"source\":" << source << ",\"executes\":" << (explain.executes() ? "true" : "false")
      << ",\"allowDml\":" << (explain.allowDml ? "true" : "false");
  if (explain.executeDmlDirective) {
    out << ",\"executeDmlDirective\":";
    range(out, *explain.executeDmlDirective);
  }
  out << ",\"range\":";
  range(out, explain.origin);
  out << '}';
}

template<class Command, class WriteName, class WriteNames>
void vitessVSchemaJson(std::ostream &out, const Command &command, WriteName name, WriteNames names) {
  constexpr const char *actions[]{"create-vindex", "drop-vindex", "add-table", "drop-table",
                                  "add-sequence", "drop-sequence", "attach-vindex", "detach-vindex",
                                  "add-auto-increment", "drop-auto-increment"};
  constexpr const char *kinds[]{"identifier", "string", "integer"};
  out << ",\"vitessVSchema\":{\"action\":" << json(actions[static_cast<std::size_t>(command.action)])
      << ",\"object\":";
  names(command.object);
  if (command.indexName) {
    out << ",\"vindex\":";
    name(*command.indexName);
  }
  if (command.indexType) {
    out << ",\"type\":";
    name(*command.indexType);
  }
  if (!command.sequence.empty()) {
    out << ",\"sequence\":";
    names(command.sequence);
  }
  out << ",\"columns\":[";
  for (std::size_t i = 0; i < command.columns.size(); ++i) {
    if (i) out << ',';
    const auto &[column, origin] = command.columns[i];
    out << "{\"name\":";
    name(column);
    out << ",\"range\":";
    range(out, origin);
    out << '}';
  }
  out << "],\"parameters\":[";
  for (std::size_t i = 0; i < command.parameters.size(); ++i) {
    if (i) out << ',';
    const auto &parameter = command.parameters[i];
    out << "{\"name\":";
    name(parameter.name);
    out << ",\"kind\":" << json(kinds[static_cast<std::size_t>(parameter.kind)]) << ",\"value\":";
    if (parameter.kind == VitessVindexValueKind::Identifier) names(parameter.identifier);
    else out << json(parameter.literal);
    out << ",\"range\":";
    range(out, parameter.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, command.origin);
  out << '}';
}

void couchbaseInsertJson(std::ostream &out, const CouchbaseInsert &insert) {
  out << ",\"couchbaseInsert\":{\"upsert\":" << (insert.upsert ? "true" : "false");
  if (insert.primaryKeyword) out << ",\"primaryKeyword\":true";
  if (insert.valuesRolesWritten) out << ",\"valuesRolesWritten\":true";
  if (insert.valuesOptionsWritten) out << ",\"valuesOptionsWritten\":true";
  if (insert.key) out << ",\"key\":" << insert.key;
  if (insert.value) out << ",\"value\":" << insert.value;
  if (insert.options) out << ",\"options\":" << insert.options;
  out << ",\"range\":";
  range(out, insert.origin);
  out << '}';
}

void couchbaseProjectionJson(std::ostream &out, std::optional<CouchbaseProjectionMode> projection,
                             const char *field = "couchbaseProjection") {
  if (!projection) return;
  constexpr const char *modes[]{"raw", "value", "element"};
  out << ',' << json(field) << ':' << json(modes[static_cast<std::size_t>(*projection)]);
}

template<class Spec, class WriteName, class WriteQualified>
void transactionJson(std::ostream &out, const std::optional<Spec> &transaction,
                     WriteName writeName, WriteQualified writeQualified) {
  out << ",\"transaction\":";
  if (!transaction) {
    out << "null";
    return;
  }
  const auto &control = *transaction;
  out << "{\"action\":" << int(control.action)
      << ",\"mode\":" << int(control.mode)
      << ",\"isolation\":" << int(control.isolation)
      << ",\"access\":" << int(control.access)
      << ",\"chain\":" << int(control.chain)
      << ",\"release\":" << int(control.release)
      << ",\"consistentSnapshot\":" << (control.consistentSnapshot ? "true" : "false")
      << ",\"deferrable\":";
  if (control.deferrable) out << (*control.deferrable ? "true" : "false");
  else out << "null";
  out << ",\"name\":";
  if (control.name) writeName(*control.name);
  else out << "null";
  if (control.snapshotAtBegin) out << ",\"snapshotAtBegin\":true";
  if (control.constraintsDeferred) {
    out << ",\"constraintMode\":" << json(*control.constraintsDeferred ? "deferred" : "immediate")
        << ",\"constraints\":[";
    for (std::size_t i = 0; i < control.constraintNames.size(); ++i) {
      if (i) out << ',';
      writeQualified(control.constraintNames[i]);
    }
    out << ']';
  }
  if (control.action == TransactionAction::OracleSet) {
    out << ",\"oracleRollbackSegment\":";
    if (control.oracleRollbackSegment) writeName(*control.oracleRollbackSegment);
    else out << "null";
    out << ",\"oracleTransactionName\":";
    if (control.oracleTransactionName) out << json(*control.oracleTransactionName);
    else out << "null";
    out << ",\"oracleNationalName\":" << (control.oracleNationalName ? "true" : "false");
  }
  if (control.cockroachTimestamp)
    out << ",\"cockroachTimestamp\":" << control.cockroachTimestamp;
  if (control.cockroachPriority != TransactionPriority::Default)
    out << ",\"cockroachPriority\":" << int(control.cockroachPriority);
  tiDbSnapshotJson(out, control.tiDbSnapshot);
  if (control.tiDbExplicitSession) out << ",\"explicitSession\":true";
  out << '}';
}
void sqlServerSetJson(std::ostream &out, const std::shared_ptr<const SqlServerSet> &setting) {
  if (!setting) return;
  out << ",\"sqlServerSet\":{\"enabled\":" << (setting->enabled ? "true" : "false") << ",\"options\":[";
  for (std::size_t i = 0; i < setting->options.size(); ++i) {
    if (i) out << ',';
    const auto *spelling = sqlServerSetSpelling(setting->options[i]);
    if (!spelling) out << "null";
    else if (spelling->statistics) out << json("STATISTICS " + std::string(spelling->name));
    else out << json(spelling->name);
  }
  out << "]}";
}

void oracleSettingsJson(std::ostream &out, const std::vector<OracleSessionSetting> &settings) {
  out << '[';
  for (std::size_t i = 0; i < settings.size(); ++i) {
    if (i) out << ',';
    const auto &setting = settings[i];
    out << "{\"parameter\":" << json(setting.parameter) << ",\"value\":" << json(setting.value)
        << ",\"kind\":" << static_cast<int>(setting.kind) << ",\"range\":";
    range(out, setting.valueOrigin);
    out << '}';
  }
  out << ']';
}
void oracleSessionJson(std::ostream &out, const std::shared_ptr<const std::vector<OracleSessionSetting>> &settings) {
  if (!settings) return;
  out << ",\"oracleSession\":";
  oracleSettingsJson(out, *settings);
}
void postgresSearchPathJson(std::ostream &out, const PgSearchPath *setting) {
  if (!setting) return;
  out << ",\"postgresSearchPath\":{\"action\":" << int(setting->action) << ",\"useDefault\":"
      << (setting->useDefault ? "true" : "false") << ",\"schemas\":[";
  bool comma = false;
  for (const auto &schema : setting->schemas) {
    if (comma) out << ',';
    comma = true;
    out << json(schema.name);
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void spannerStreamJson(std::ostream &out, const std::shared_ptr<const Spec> &stream, WriteNames writeNames) {
  if (!stream) return;
  constexpr std::array<std::string_view, 6> actions{
      "create", "drop", "set-tracking", "drop-tracking", "set-options", "reset-options"};
  constexpr std::array<std::string_view, 3> modes{"none", "all", "tables"};
  constexpr std::array<std::string_view, 7> options{
      "retention_period", "value_capture_type", "exclude_ttl_deletes", "exclude_insert",
      "exclude_update", "exclude_delete", "allow_txn_exclusion"};
  constexpr std::array<std::string_view, 4> captures{
      "OLD_AND_NEW_VALUES", "NEW_ROW", "NEW_VALUES", "NEW_ROW_AND_OLD_VALUES"};
  out << ",\"spannerChangeStream\":{\"action\":" << json(actions.at(static_cast<std::size_t>(stream->action)))
      << ",\"tracking\":" << json(modes.at(static_cast<std::size_t>(stream->tracking)))
      << ",\"guarded\":" << (stream->guarded ? "true" : "false") << ",\"name\":";
  writeNames(stream->name);
  out << ",\"origin\":";
  range(out, stream->origin);
  out << ",\"targets\":[";
  bool comma = false;
  for (const auto &target : stream->targets) {
    if (std::exchange(comma, true)) out << ',';
    out << "{\"table\":";
    writeNames(target.table);
    out << ",\"columns\":";
    if (target.columns) writeNames(*target.columns);
    else out << "null";
    out << ",\"origin\":";
    range(out, target.origin);
    out << '}';
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &option : stream->options) {
    if (std::exchange(comma, true)) out << ',';
    out << "{\"name\":" << json(options.at(static_cast<std::size_t>(option.kind))) << ",\"value\":";
    if (const auto *duration = std::get_if<SpannerStreamDuration>(&option.value))
      out << "{\"spelling\":" << json(duration->spelling) << ",\"seconds\":" << duration->seconds << '}';
    else if (const auto *capture = std::get_if<SpannerStreamCapture>(&option.value))
      out << json(captures.at(static_cast<std::size_t>(*capture)));
    else if (const auto *flag = std::get_if<bool>(&option.value))
      out << (*flag ? "true" : "false");
    else out << "null";
    out << ",\"origin\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames, class WriteFilter>
void postgresPublicationJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
                             WriteNames writeNames, WriteFilter writeFilter) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->names)>;
  out << ",\"postgresPublication\":{\"action\":" << json(pgPublicationActionName(command->action)) << ",\"names\":";
  writeNames(command->names);
  out << ",\"allTables\":" << (command->allTables ? "true" : "false")
      << ",\"allSequences\":" << (command->allSequences ? "true" : "false")
      << ",\"ifExists\":" << (command->ifExists ? "true" : "false");
  if (command->rename) {
    out << ",\"rename\":";
    writeNames(Names{*command->rename});
  }
  if (command->owner) {
    out << ",\"owner\":";
    if (command->owner->name) writeNames(Names{*command->owner->name});
    else out << json(postgresRoleReferenceName(command->owner->kind));
  }
  if (command->options) {
    const auto &options = *command->options;
    if (options.publish) out << ",\"publish\":" << json(pgPublicationOperationsText(*options.publish));
    if (options.viaPartitionRoot)
      out << ",\"viaPartitionRoot\":" << (*options.viaPartitionRoot ? "true" : "false");
    if (options.generatedColumns)
      out << ",\"generatedColumns\":" << json(*options.generatedColumns == PgPublicationGeneratedColumns::Stored ? "stored" : "none");
  }
  const auto members = [&](std::string_view key, const auto &list) {
    out << ',' << json(key) << ":[";
    bool comma = false;
    for (const auto &member : list) {
      if (comma) out << ',';
      comma = true;
      const auto kind = member.kind == PgPublicationMemberKind::Table ? "table" :
          member.kind == PgPublicationMemberKind::Schema ? "schema" : "current schema";
      out << "{\"kind\":" << json(kind) << ",\"name\":";
      writeNames(member.name);
      out << ",\"range\":";
      range(out, member.origin);
      out << ",\"columns\":";
      writeNames(member.columns);
      if (member.inheritance != TableInheritance::Default)
        out << ",\"inheritance\":" << json(member.inheritance == TableInheritance::Only ? "only" : "descendants");
      if (member.filter) writeFilter(*member.filter);
      out << '}';
    }
    out << ']';
  };
  members("members", command->members);
  members("exclusions", command->exclusions);
  out << '}';
}
template<class Spec, class WriteNames>
void postgresSubscriptionJson(std::ostream &out, const std::shared_ptr<const Spec> &command, WriteNames writeNames) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->publications)>;
  out << ",\"postgresSubscription\":{\"action\":" << json(pgSubscriptionActionName(command->action)) << ",\"name\":";
  writeNames(Names{command->name});
  out << ",\"nameRange\":";
  range(out, command->nameOrigin);
  if (command->connection) {
    out << ",\"connection\":\"[redacted]\",\"connectionRange\":";
    range(out, command->connectionOrigin);
  }
  if (command->server) {
    out << ",\"server\":";
    writeNames(Names{*command->server});
  }
  if (command->rename) {
    out << ",\"rename\":";
    writeNames(Names{*command->rename});
  }
  if (command->owner) {
    out << ",\"owner\":";
    if (command->owner->name) writeNames(Names{*command->owner->name});
    else out << json(postgresRoleReferenceName(command->owner->kind));
  }
  if (command->skipLsn) out << ",\"skipLsn\":" << json(std::to_string(*command->skipLsn));
  out << ",\"publications\":";
  writeNames(command->publications);
  out << ",\"settings\":[";
  bool comma = false;
  for (const auto &option : command->settings) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(pgSubscriptionOptionName(option.option)) << ",\"value\":";
    if (const auto *boolean = std::get_if<bool>(&option.value)) out << (*boolean ? "true" : "false");
    else if (const auto *integer = std::get_if<std::int32_t>(&option.value)) out << *integer;
    else if (const auto *duration = std::get_if<PgSubscriptionDuration>(&option.value))
      out << json(duration->setting) << ",\"milliseconds\":" << duration->milliseconds;
    else out << json(std::get<std::string>(option.value));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void postgresReindexJson(std::ostream &out, const std::shared_ptr<const Spec> &index, WriteNames writeNames) {
  if (!index) return;
  out << ",\"postgresReindex\":{\"target\":" << json(pgReindexTargetName(index->target)) << ",\"name\":";
  writeNames(index->name);
  if (!index->name.empty()) {
    out << ",\"nameRange\":";
    range(out, index->nameOrigin);
  }
  if (index->tablespace) {
    out << ",\"tablespace\":";
    using Names = std::decay_t<decltype(index->name)>;
    writeNames(Names{*index->tablespace});
  }
  if (index->verbose) out << ",\"verbose\":" << (*index->verbose ? "true" : "false");
  if (index->concurrently) out << ",\"concurrentlyOption\":" << (*index->concurrently ? "true" : "false");
  out << ",\"concurrently\":" << (index->usesConcurrentRebuild() ? "true" : "false")
      << ",\"partitionedTarget\":" << (index->partitionedTarget ? "true" : "false") << '}';
}
template<class Spec, class WriteNames>
void postgresRepackJson(std::ostream &out, const std::shared_ptr<const Spec> &repack, WriteNames writeNames) {
  if (!repack) return;
  out << ",\"postgresRepack\":{\"table\":";
  writeNames(repack->table);
  out << ",\"tableRange\":";
  range(out, repack->tableOrigin);
  out << ",\"columns\":";
  writeNames(repack->columns);
  if (repack->usingIndex) out << ",\"usingIndex\":true";
  if (repack->index) {
    out << ",\"index\":";
    using Names = std::decay_t<decltype(repack->columns)>;
    writeNames(Names{*repack->index});
    out << ",\"indexRange\":";
    range(out, repack->indexOrigin);
  }
  const auto option = [&](std::string_view key, const std::optional<bool> &value) {
    if (value) out << ',' << json(key) << ':' << (*value ? "true" : "false");
  };
  option("verbose", repack->settings.verbose);
  option("analyze", repack->settings.analyze);
  option("concurrently", repack->settings.concurrently);
  out << '}';
}
void postgresWalWaitJson(std::ostream &out, const std::shared_ptr<const PgWalWait> &wait) {
  if (!wait) return;
  out << ",\"postgresWalWait\":{\"lsn\":" << json(std::to_string(wait->lsn))
      << ",\"lsnRange\":";
  range(out, wait->lsnOrigin);
  if (wait->mode) out << ",\"mode\":" << json(pgWalWaitModeName(*wait->mode));
  if (wait->timeoutMilliseconds) out << ",\"timeoutMilliseconds\":" << *wait->timeoutMilliseconds;
  if (wait->noThrow) out << ",\"noThrow\":" << (*wait->noThrow ? "true" : "false");
  out << '}';
}
template <class Name, class Emit>
void postgresNotificationJson(std::ostream &out, const std::shared_ptr<const BasicPgNotification<Name>> &notification,
                              Emit emitName) {
  if (!notification) return;
  out << ",\"postgresNotification\":{\"channel\":";
  if (notification->channel) emitName(*notification->channel);
  else out << "null";
  if (notification->payload) {
    out << ",\"payload\":" << json(*notification->payload) << ",\"payloadRange\":";
    range(out, notification->payloadOrigin);
  }
  out << '}';
}
void postgresRuntimeSettingJson(std::ostream &out, const PgRuntimeSetting *setting) {
  if (!setting) return;
  out << ",\"postgresRuntimeSetting\":{\"action\":" << int(setting->action) << ",\"form\":" << int(setting->form)
      << ",\"parameter\":";
  strings(out, setting->parameter);
  out << ",\"range\":";
  range(out, setting->parameterOrigin);
  if (const auto &system = setting->system) {
    out << ",\"system\":{\"range\":";
    range(out, system->origin);
    const auto option = [&](const char *name, const std::optional<SourceRange> &source) {
      if (!source) return;
      out << ',' << json(name) << ':';
      range(out, *source);
    };
    option("cluster", system->cluster);
    option("reload", system->reload);
    option("force", system->force);
    out << '}';
  }
  if (setting->ivoryCompatibility) {
    out << ",\"ivorySqlMode\":";
    if (const auto mode = setting->ivoryCompatibility->value)
      out << json(*mode == IvorySqlMode::Oracle ? "oracle" : "pg");
    else out << "null";
  }
  if (setting->edbAssignment && setting->edbAssignment->setting == EdbCompatibilitySetting::DefaultWithRowIds) {
    out << ",\"edbDefaultWithRowIds\":";
    if (const auto enabled = setting->edbAssignment->enabled) out << (*enabled ? "true" : "false");
    else out << "null";
  }
  if (const auto &policy = setting->crateObjectKeyPolicy) {
    out << ",\"crateErrorOnUnknownObjectKey\":";
    if (policy->errorOnUnknownKey) out << (*policy->errorOnUnknownKey ? "true" : "false");
    else out << "null";
  }
  if (const auto &assignment = setting->redshiftAssignment) {
    out << ",\"redshiftSuperOption\":" << int(assignment->option) << ",\"enabled\":";
    if (assignment->enabled) out << (*assignment->enabled ? "true" : "false");
    else out << "null";
  }
  if (setting->polarPartitionValidation) {
    out << ",\"polarSkipPartitionValidation\":";
    if (const auto skip = setting->polarPartitionValidation->skip) out << (*skip ? "true" : "false");
    else out << "null";
  }
  out << ",\"values\":[";
  bool comma = false;
  for (const auto &value : setting->values) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(value.kind) << ",\"value\":" << json(value.value) << ",\"range\":";
    range(out, value.origin);
    if (value.kind == PgSettingValueKind::Interval)
      out << ",\"intervalFields\":" << int(value.intervalFields);
    if (value.intervalPrecision) out << ",\"intervalPrecision\":" << *value.intervalPrecision;
    out << '}';
  }
  out << "]}";
}
template<class Name, class WriteName>
void postgresRoleJson(std::ostream &out, const std::shared_ptr<const BasicPgRole<Name>> &role, WriteName writeName) {
  if (!role) return;
  out << ",\"postgresRole\":{\"action\":" << int(role->action) << ",\"spelling\":" << int(role->spelling)
      << ",\"all\":" << (role->all ? "true" : "false") << ",\"ifExists\":" << (role->ifExists ? "true" : "false");
  const auto list = [&](std::string_view key, const auto &refs) {
    out << ',' << json(key) << ":[";
    bool comma = false;
    for (const auto &ref : refs) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":" << int(ref.kind) << ",\"name\":";
      if (ref.name) writeName(*ref.name);
      else out << "null";
      out << ",\"range\":";
      range(out, ref.origin);
      out << '}';
    }
    out << ']';
  };
  list("targets", role->targets);
  if (!role->members.empty()) list("members", role->members);
  if (role->newName) { out << ",\"newName\":"; writeName(*role->newName); }
  if (role->database) { out << ",\"database\":"; writeName(*role->database); }
  if (role->connectionLimit) out << ",\"connectionLimit\":" << *role->connectionLimit;
  if (role->validUntil) out << ",\"validUntil\":" << json(*role->validUntil);
  if (role->sysid) out << ",\"sysid\":" << *role->sysid;
  if (role->password) {
    out << ",\"password\":{\"present\":" << (role->password->value ? "true" : "false")
        << ",\"encryptedKeyword\":" << (role->password->encrypted ? "true" : "false") << '}';
  }
  if (role->setting) {
    postgresRuntimeSettingJson(out, std::get_if<PgRuntimeSetting>(&*role->setting));
    postgresSearchPathJson(out, std::get_if<PgSearchPath>(&*role->setting));
    if (const auto *current = std::get_if<PgRoleSettingFromCurrent>(&*role->setting)) {
      out << ",\"settingFromCurrent\":";
      strings(out, current->parameter);
    }
  }
  out << ",\"attributes\":{";
  bool comma = false;
  for (const auto &[kind, enabled] : role->flags) {
    const auto flag = std::find_if(postgresRoleFlags.begin(), postgresRoleFlags.end(),
        [&](const auto &entry) { return entry.kind == kind; });
    if (flag == postgresRoleFlags.end()) continue;
    if (comma) out << ',';
    comma = true;
    out << json(flag->enabled) << ':' << (enabled ? "true" : "false");
  }
  out << "},\"membership\":[";
  comma = false;
  for (const auto &membership : role->membership) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(membership.kind);
    list("roles", membership.roles);
    out << '}';
  }
  out << "]}";
}
template<class Trigger, class WriteName, class WriteNames>
void postgresEventTriggerJson(std::ostream &out, const std::shared_ptr<const Trigger> &trigger,
                               WriteName writeName, WriteNames writeNames) {
  if (!trigger) return;
  out << ",\"postgresEventTrigger\":{\"action\":" << int(trigger->action) << ",\"name\":";
  writeName(trigger->name);
  if (trigger->action == PgEventTriggerAction::Create) {
    out << ",\"event\":" << json(std::string(postgresEventTriggerEventName(trigger->event))) << ",\"function\":";
    writeNames(trigger->function);
    out << ",\"tags\":";
    strings(out, trigger->tags);
    out << ",\"executeProcedure\":" << (trigger->executeProcedure ? "true" : "false");
  }
  if (trigger->rename) {
    out << ",\"rename\":";
    writeName(*trigger->rename);
  }
  if (trigger->owner) {
    out << ",\"ownerKind\":" << int(trigger->owner->kind);
    if (trigger->owner->name) {
      out << ",\"owner\":";
      writeName(*trigger->owner->name);
    }
  }
  if (trigger->action == PgEventTriggerAction::Comment)
    out << ",\"comment\":" << (trigger->comment ? json(*trigger->comment) : "null");
  out << ",\"fireMode\":" << int(trigger->fireMode) << ",\"dropBehavior\":" << int(trigger->dropBehavior)
      << ",\"guarded\":" << (trigger->guarded ? "true" : "false") << '}';
}
template<class Command, class WriteName, class WriteNames>
void postgresForeignDataJson(std::ostream &out, const std::shared_ptr<const Command> &command,
                             WriteName writeName, WriteNames writeNames) {
  if (!command) return;
  out << ",\"postgresForeignData\":{\"action\":" << int(command->action)
      << ",\"object\":" << int(command->object)
      << ",\"guarded\":" << (command->guarded ? "true" : "false")
      << ",\"dropBehavior\":" << int(command->dropBehavior) << ",\"filter\":" << int(command->filter)
      << ",\"setVersion\":" << (command->setVersion ? "true" : "false");
  const auto field = [&](const char *key, const auto &value, auto write) {
    if (!value) return;
    out << ',' << json(key) << ':';
    write(*value);
  };
  for (const auto item : {std::pair{"name", &command->name}, {"server", &command->server},
                          {"wrapper", &command->wrapper}, {"rename", &command->rename},
                          {"namespaceTarget", &command->namespaceTarget}})
    field(item.first, *item.second, writeName);
  for (const auto item : {std::pair{"handler", &command->handler}, {"validator", &command->validator},
                          {"connection", &command->connection}})
    field(item.first, *item.second, writeNames);
  const auto role = [&](const auto &reference) {
    out << "{\"kind\":" << int(reference.kind);
    field("name", reference.name, writeName);
    out << '}';
  };
  field("principal", command->principal, role);
  field("owner", command->owner, role);
  if (!command->tables.empty()) {
    out << ",\"tables\":[";
    for (std::size_t i = 0; i < command->tables.size(); ++i) {
      if (i) out << ',';
      writeName(command->tables[i]);
    }
    out << ']';
  }
  field("serverType", command->serverType, [&](const auto &value) { out << json(value); });
  field("serverVersion", command->serverVersion, [&](const auto &value) { out << json(value); });
  if (!command->options.empty()) {
    out << ",\"options\":[";
    for (std::size_t i = 0; i < command->options.size(); ++i) {
      if (i) out << ',';
      const auto &option = command->options[i];
      out << "{\"action\":" << int(option.action) << ",\"name\":" << json(option.name);
      if (option.value) out << ",\"value\":\"[redacted]\"";
      out << '}';
    }
    out << ']';
  }
  out << '}';
}
template<class Qualified, class WriteNames>
void oracleSynonymJson(std::ostream &out, const std::shared_ptr<const BasicOracleSynonym<Qualified>> &synonym,
                       WriteNames writeNames) {
  if (!synonym) return;
  out << ",\"oracleSynonym\":{\"action\":" << int(synonym->action) << ",\"name\":";
  writeNames(synonym->name);
  out << ",\"nameRange\":";
  range(out, synonym->nameOrigin);
  if (!synonym->target.empty()) {
    out << ",\"target\":";
    writeNames(synonym->target);
    out << ",\"targetRange\":";
    range(out, synonym->targetOrigin);
  }
  if (!synonym->databaseLink.empty()) {
    out << ",\"databaseLink\":";
    writeNames(synonym->databaseLink);
  }
  if (!synonym->newOwner.empty()) {
    out << ",\"newOwner\":";
    writeNames(synonym->newOwner);
  }
  out << ",\"sharing\":" << int(synonym->sharing);
  if (synonym->editionable) out << ",\"editionable\":" << (*synonym->editionable ? "true" : "false");
  out << ",\"public\":" << (synonym->publicSynonym ? "true" : "false")
      << ",\"replace\":" << (synonym->replace ? "true" : "false")
      << ",\"guarded\":" << (synonym->guarded ? "true" : "false")
      << ",\"force\":" << (synonym->force ? "true" : "false") << '}';
}
template<class Link, class WriteName, class WriteNames>
void oracleDatabaseLinkJson(std::ostream &out, const std::shared_ptr<const Link> &link,
                            WriteName writeName, WriteNames writeNames) {
  if (!link) return;
  out << ",\"oracleDatabaseLink\":{\"action\":" << int(link->action)
      << ",\"name\":" << json(link->name) << ",\"mode\":" << int(link->mode)
      << ",\"shared\":" << (link->shared ? "true" : "false")
      << ",\"public\":" << (link->publicLink ? "true" : "false")
      << ",\"guarded\":" << (link->guarded ? "true" : "false") << ",\"nameRange\":";
  range(out, link->nameOrigin);
  const auto identity = [&](const char *key, const auto &value) {
    if (!value) return;
    out << ',' << json(key) << ":{";
    if (value->password) {
      out << "\"user\":";
      writeName(value->user);
      out << ",\"password\":\"[redacted]\"";
    } else {
      out << "\"credential\":";
      writeNames(value->credential);
    }
    out << '}';
  };
  identity("connection", link->connection);
  identity("authentication", link->authentication);
  if (link->service) out << ",\"service\":\"[redacted]\"";
  if (link->edbConnector)
    out << ",\"edbConnector\":" << json(*link->edbConnector == EdbDatabaseLinkConnector::Oci ? "oci" : "postgres_fdw");
  if (link->edbOwner) {
    out << ",\"edbOwner\":{\"kind\":" << int(link->edbOwner->kind) << ",\"range\":";
    range(out, link->edbOwner->origin);
    if (link->edbOwner->name) {
      out << ",\"name\":";
      writeName(*link->edbOwner->name);
    }
    out << '}';
  }
  out << '}';
}
void oracleDatabaseLinkReferenceJson(std::ostream &out, const std::optional<OracleDatabaseLinkReference> &link) {
  if (!link) return;
  out << ",\"oracleDatabaseLink\":{\"name\":" << json(link->name) << ",\"range\":";
  range(out, link->origin);
  out << '}';
}
void informixDatabaseSessionJson(std::ostream &out, const std::shared_ptr<const InformixDatabaseSession> &session) {
  if (!session) return;
  out << ",\"informixDatabaseSession\":{\"action\":" << json(session->close ? "close" : "open")
      << ",\"range\":";
  range(out, session->origin);
  if (!session->close) {
    out << ",\"database\":" << json(session->database) << ",\"nameRange\":";
    range(out, session->nameOrigin);
    if (!session->server.empty()) out << ",\"server\":" << json(session->server);
    if (session->exclusive) out << ",\"exclusive\":true";
    if (session->quoted) out << ",\"quoted\":true";
    if (session->path) out << ",\"path\":true";
  }
  out << '}';
}
template<class Name, class WriteName>
void informixLocationJson(std::ostream &out, const std::shared_ptr<const BasicInformixRelationLocation<Name>> &location,
                          WriteName writeName) {
  if (!location) return;
  out << ",\"informixLocation\":{\"range\":";
  range(out, location->origin);
  if (location->database) {
    out << ",\"database\":";
    writeName(*location->database);
  }
  if (location->server) {
    out << ",\"server\":";
    writeName(*location->server);
  }
  out << '}';
}
template<class Name, class WriteName>
void oracleStorageJson(std::ostream &out, const std::shared_ptr<const BasicOracleStorage<Name>> &storage,
                       WriteName writeName) {
  if (!storage) return;
  out << ",\"oracleStorage\":{\"action\":" << int(storage->action) << ",\"kind\":" << int(storage->kind)
      << ",\"extents\":" << int(storage->extents) << ",\"state\":" << int(storage->state) << ",\"range\":";
  range(out, storage->origin);
  const auto flag = [&](std::string_view key, std::optional<bool> value) {
    if (value) out << ',' << json(key) << ':' << (*value ? "true" : "false");
  };
  const auto named = [&](std::string_view key, const auto &value) {
    if (!value) return;
    out << ',' << json(key) << ':';
    writeName(*value);
  };
  const auto size = [&](std::string_view key, const std::optional<OracleStorageSize> &value) {
    if (value) out << ',' << json(key) << ":{\"written\":" << json(oracleStorageSizeText(*value))
                   << ",\"bytes\":" << value->bytes() << '}';
  };
  const auto automatic = [&](const std::optional<OracleFileAutoextend> &setting) {
    if (!setting) return;
    out << ",\"autoextend\":{\"enabled\":" << (setting->enabled ? "true" : "false");
    if (setting->unlimited) flag("unlimited", true);
    size("next", setting->next);
    size("maximum", setting->maximum);
    out << '}';
  };
  named("name", storage->name);
  named("rename", storage->rename);
  named("group", storage->group);
  flag("guarded", storage->guarded);
  flag("bigfile", storage->bigfile);
  flag("tempfile", storage->tempfile || storage->kind == OracleStorageKind::Temporary);
  flag("logging", storage->logging);
  flag("forceLogging", storage->forceLogging);
  flag("segmentAuto", storage->segmentAuto);
  flag("flashback", storage->flashback);
  flag("retention", storage->retention);
  flag("clearGroup", storage->clearGroup);
  flag("includingContents", storage->includingContents);
  flag("removeFiles", storage->removeFiles);
  flag("cascadeConstraints", storage->cascadeConstraints);
  size("size", storage->size);
  size("blockSize", storage->blockSize);
  size("minimumExtent", storage->minimumExtent);
  size("uniformSize", storage->uniformSize);
  automatic(storage->autoextend);
  if (storage->reference) {
    out << ",\"reference\":";
    if (const auto *path = std::get_if<std::string>(&*storage->reference)) out << json(*path);
    else out << std::get<std::uint64_t>(*storage->reference);
  }
  if (!storage->files.empty()) {
    out << ",\"files\":[";
    bool first = true;
    for (const auto &file : storage->files) {
      if (!first) out << ',';
      first = false;
      out << "{\"reuse\":" << (file.reuse ? "true" : "false");
      if (file.name) out << ",\"name\":" << json(*file.name);
      size("size", file.size);
      automatic(file.autoextend);
      out << '}';
    }
    out << ']';
  }
  out << '}';
}
template <class Name, class Qualified, class WriteNames>
void oraclePrivilegeJson(std::ostream &out,
    const std::shared_ptr<const BasicOraclePrivilegeChange<Name, Qualified>> &grant, WriteNames writeNames) {
  if (!grant) return;
  out << ",\"oraclePrivilege\":{\"target\":";
  writeNames(grant->target);
  if (grant->targetKind) {
    const auto name = oraclePrivilegeTargetName(*grant->targetKind);
    out << ",\"targetKind\":" << json(name.empty() ? "OBJECT" : name) << ",\"targetRange\":";
    range(out, grant->targetOrigin);
  }
  out << ",\"delegation\":" << json(oraclePrivilegeDelegationName(grant->delegation))
      << ",\"container\":" << int(grant->container) << ",\"hierarchy\":" << (grant->hierarchy ? "true" : "false")
      << ",\"cascadeConstraints\":" << (grant->cascadeConstraints ? "true" : "false")
      << ",\"force\":" << (grant->force ? "true" : "false") << ",\"items\":[";
  bool comma = false;
  for (const auto &item : grant->items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"range\":";
    range(out, item.origin);
    if (item.role) {
      out << ",\"role\":";
      writeNames(Qualified{*item.role});
    } else out << ",\"privilege\":" << json(item.keyword);
    out << ",\"columns\":";
    writeNames(item.columns);
    out << '}';
  }
  out << "],\"grantees\":[";
  comma = false;
  for (const auto &grantee : grant->grantees) {
    if (comma) out << ',';
    comma = true;
    out << "{\"range\":";
    range(out, grantee.origin);
    if (grantee.name) {
      out << ",\"name\":";
      writeNames(Qualified{*grantee.name});
    } else out << ",\"public\":true";
    out << '}';
  }
  out << "]}";
}
template <class Name, class Qualified, class WriteNames>
void postgresExtensionJson(std::ostream &out, const Compilation &compilation,
    const std::shared_ptr<const BasicPgExtension<Name, Qualified>> &edit, WriteNames writeNames) {
  if (!edit) return;
  out << ",\"postgresExtension\":{\"action\":" << json(postgresExtensionActionName(edit->action)) << ",\"names\":";
  writeNames(edit->names);
  out << ",\"hasExistenceGuard\":" << (edit->hasExistenceGuard ? "true" : "false")
      << ",\"cascade\":" << (edit->cascade ? "true" : "false")
      << ",\"dropBehavior\":" << int(edit->dropBehavior) << ",\"range\":";
  range(out, edit->origin);
  if (edit->schema) {
    out << ",\"schema\":";
    writeNames(Qualified{*edit->schema});
  }
  if (edit->version) out << ",\"version\":" << json(*edit->version);
  if (edit->member) {
    const auto &member = *edit->member;
    out << ",\"member\":{\"kind\":" << json(postgresExtensionMemberName(member.kind)) << ",\"name\":";
    writeNames(member.name);
    out << ",\"range\":";
    range(out, member.origin);
    if (member.accessMethod) {
      out << ",\"accessMethod\":";
      writeNames(Qualified{*member.accessMethod});
    }
    if (member.language) {
      out << ",\"language\":";
      writeNames(Qualified{*member.language});
    }
    if (member.sourceType) {
      out << ",\"sourceType\":";
      dumpTypeSpec(out, compilation, *member.sourceType);
    }
    if (member.targetType) {
      out << ",\"targetType\":";
      dumpTypeSpec(out, compilation, *member.targetType);
    }
    if (member.signature) {
      out << ",\"signature\":[";
      for (std::size_t i = 0; i < member.signature->arguments.size(); ++i) {
        if (i) out << ',';
        const auto &argument = member.signature->arguments[i];
        out << "{\"mode\":" << int(argument.mode);
        if (argument.name) {
          out << ",\"name\":";
          writeNames(Qualified{*argument.name});
        }
        out << ",\"type\":";
        dumpTypeSpec(out, compilation, argument.type);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << '}';
}

template <class Name, class Qualified, class WriteNames>
void postgresPrivilegeJson(std::ostream &out, const Compilation &compilation,
    const std::shared_ptr<const BasicPgPrivilegeChange<Name, Qualified>> &change, WriteNames writeNames) {
  if (!change) return;
  const auto principal = [&](const auto &role) {
    out << "{\"kind\":" << int(role.kind) << ",\"range\":";
    range(out, role.origin);
    if (role.name) {
      out << ",\"name\":";
      writeNames(Qualified{*role.name});
    }
    out << '}';
  };
  out << ",\"postgresPrivilege\":{\"allInSchema\":" << (change->allInSchema ? "true" : "false");
  if (change->objectKind) out << ",\"objectKind\":" << json(postgresPrivilegeObjectName(*change->objectKind));
  out << ",\"roles\":";
  writeNames(change->roles);
  out << ",\"privileges\":[";
  bool comma = false;
  for (const auto &privilege : change->privileges) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(postgresPrivilegeName(privilege.kind)) << ",\"columns\":";
    writeNames(privilege.columns);
    out << ",\"range\":";
    range(out, privilege.origin);
    out << '}';
  }
  out << "],\"targets\":[";
  comma = false;
  for (const auto &object : change->objects) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeNames(object.name);
    out << ",\"range\":";
    range(out, object.origin);
    if (object.oid) out << ",\"oid\":" << *object.oid;
    if (object.signature) {
      out << ",\"signature\":[";
      bool argumentComma = false;
      for (const auto &argument : object.signature->arguments) {
        if (argumentComma) out << ',';
        argumentComma = true;
        out << "{\"mode\":" << int(argument.mode);
        if (argument.name) {
          out << ",\"name\":";
          writeNames(Qualified{*argument.name});
        }
        out << ",\"type\":";
        dumpTypeSpec(out, compilation, argument.type);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"grantees\":[";
  comma = false;
  for (const auto &role : change->grantees) {
    if (comma) out << ',';
    comma = true;
    principal(role);
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &[option, enabled] : change->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(postgresPrivilegeOptionName(option)) << ",\"enabled\":" << (enabled ? "true" : "false") << '}';
  }
  out << "],\"behavior\":" << int(change->behavior);
  if (change->revokeOption) out << ",\"revokeOption\":" << json(postgresPrivilegeOptionName(*change->revokeOption));
  if (change->grantor) {
    out << ",\"grantor\":";
    principal(*change->grantor);
  }
  out << '}';
}
void mysqlSignalJson(std::ostream &out, const std::shared_ptr<const MySqlSignalSpec> &signal,
                     const std::vector<ExprId> &values) {
  if (!signal) return;
  out << ",\"mysqlSignal\":{\"resignal\":" << (signal->resignal ? "true" : "false") << ",\"sqlState\":" << json(signal->sqlState);
  if (signal->conditionName) out << ",\"conditionName\":" << json(*signal->conditionName);
  out << ",\"conditionRange\":";
  range(out, signal->stateOrigin);
  out << ",\"assignments\":[";
  for (std::size_t i = 0; i < signal->assignments.size(); ++i) {
    if (i) out << ',';
    const auto &assignment = signal->assignments[i];
    const auto *field = mysqlDiagnosticInfo(assignment.field);
    out << "{\"field\":" << json(field ? field->spelling : "") << ",\"value\":" << values.at(i) << ",\"range\":";
    range(out, assignment.origin);
    out << '}';
  }
  out << "]}";
}
void mySqlFileFormatJson(std::ostream &out, const MySqlFileFormat &format) {
  out << "{\"delimiters\":[";
  for (std::size_t i = 0; i < format.delimiters.size(); ++i) {
    if (i) out << ',';
    const auto &item = format.delimiters[i];
    out << "{\"group\":" << json(mySqlLineDelimiter(item.kind) ? "lines" : "fields")
        << ",\"kind\":" << json(mySqlFileDelimiterName(item.kind)) << ",\"value\":" << json(item.value)
        << ",\"range\":";
    range(out, item.origin);
    out << '}';
  }
  out << ']';
  if (format.characterSet) out << ",\"characterSet\":" << json(*format.characterSet);
  out << '}';
}
void mySqlFileOutputJson(std::ostream &out, const std::shared_ptr<const MySqlFileOutput> &output) {
  if (!output) return;
  out << ",\"mysqlFileOutput\":{\"kind\":" << json(output->dumpFile ? "DUMPFILE" : "OUTFILE")
      << ",\"placement\":" << int(output->placement) << ",\"file\":" << json(output->filePath)
      << ",\"range\":";
  range(out, output->origin);
  out << ",\"format\":";
  mySqlFileFormatJson(out, output->format);
  out << '}';
}
void mySqlSelectIntoJson(std::ostream &out, const std::shared_ptr<const MySqlSelectInto> &into) {
  if (!into) return;
  out << ",\"mysqlSelectInto\":{\"placement\":" << int(into->placement) << ",\"range\":";
  range(out, into->origin);
  out << ",\"targets\":[";
  for (std::size_t i = 0; i < into->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = into->targets[i];
    out << (target.userVariable ? "{\"userVariable\":" : "{\"localName\":") << json(target.name);
    if (target.localSymbol) out << ",\"localSymbol\":" << target.localSymbol;
    out << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << "]}";
}
void mySqlLoadDataJson(std::ostream &out, const std::shared_ptr<const MySqlLoadData> &load) {
  if (!load) return;
  out << ",\"mysqlLoadData\":{\"local\":" << (load->local ? "true" : "false")
      << ",\"priority\":" << int(load->priority) << ",\"duplicates\":" << int(load->duplicates)
      << ",\"file\":" << json(load->filePath) << ",\"fileRange\":";
  range(out, load->fileOrigin);
  out << ",\"format\":";
  mySqlFileFormatJson(out, load->format);
  if (load->skipRows) out << ",\"skipRows\":" << *load->skipRows;
  if (load->inputFields) {
    out << ",\"inputFields\":[";
    for (std::size_t i = 0; i < load->inputFields->size(); ++i) {
      if (i) out << ',';
      const auto &field = load->inputFields->at(i);
      if (field.column) out << "{\"columnIndex\":" << *field.column << '}';
      else out << "{\"userVariable\":" << json(field.userVariable) << '}';
    }
    out << ']';
  }
  out << '}';
}
void mysqlSetVariablesJson(std::ostream &out, const std::shared_ptr<const std::vector<MySqlSetTarget>> &targets,
                           const std::vector<ExprId> &values) {
  if (!targets) return;
  out << ",\"mysqlSetVariables\":[";
  for (std::size_t i = 0; i < targets->size(); ++i) {
    if (i) out << ',';
    const auto &target = targets->at(i);
    out << "{\"kind\":" << int(target.kind) << ",\"scope\":" << int(target.scope) << ",\"name\":[";
    bool comma = false;
    for (const auto &part : target.name) {
      if (comma) out << ',';
      comma = true;
      out << json(part);
    }
    out << "],\"value\":" << values.at(i) << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << ']';
}
void db2PathJson(std::ostream &out, const std::shared_ptr<const Db2PathSetting> &setting) {
  if (!setting) return;
  out << ",\"db2SetPath\":[";
  bool comma = false;
  for (const auto &term : setting->terms) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(term.kind) << ",\"value\":" << json(term.value)
        << ",\"range\":[" << term.origin.begin << ',' << term.origin.end << "]}";
  }
  out << ']';
}

template<class Command, class WriteNames, class WriteName>
void db2iLabelJson(std::ostream &out, const Command &label, WriteNames names, WriteName name) {
  constexpr const char *styles[]{"object-text", "column-text", "column-heading"};
  out << ",\"db2iLabel\":{\"table\":";
  names(label.table);
  out << ",\"range\":";
  range(out, label.origin);
  out << ",\"entries\":[";
  for (std::size_t index = 0; index < label.entries.size(); ++index) {
    if (index) out << ',';
    const auto &entry = label.entries[index];
    out << "{\"style\":" << json(styles[static_cast<std::size_t>(entry.style)])
        << ",\"text\":" << json(entry.text);
    if (entry.column) {
      out << ",\"column\":";
      name(*entry.column);
      out << ",\"columnRange\":";
      range(out, entry.columnOrigin);
    }
    if (entry.resolvedColumn) {
      out << ",\"resolvedColumn\":";
      name(*entry.resolvedColumn);
    }
    out << ",\"textRange\":";
    range(out, entry.textOrigin);
    out << '}';
  }
  out << "]}";
}

void db2zStorageJson(std::ostream &out, const std::shared_ptr<const Db2zStorageCommand> &command) {
  if (!command) return;
  constexpr std::string_view encodings[]{"ascii", "ebcdic", "unicode"};
  const auto identifier = [&](const Db2zIdentifier &value) {
    out << "{\"name\":" << json(value.name) << ",\"range\":";
    range(out, value.origin);
    out << '}';
  };
  const auto optional = [&](std::string_view key, const std::optional<Db2zIdentifier> &value) {
    if (!value) return;
    out << ',' << json(key) << ':';
    identifier(*value);
  };
  const auto volumes = [&](std::string_view key, const std::vector<Db2zIdentifier> &values) {
    if (values.empty()) return;
    out << ',' << json(key) << ":[";
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i) out << ',';
      identifier(values[i]);
    }
    out << ']';
  };
  const auto marker = [&](std::string_view key, const std::optional<SourceRange> &origin) {
    if (!origin) return;
    out << ',' << json(key) << ':';
    range(out, *origin);
  };
  const auto encoding = [&](const std::optional<Db2zEncodingClause> &scheme, const std::optional<Db2zCodePage> &ccsid) {
    if (scheme) {
      out << ",\"encoding\":{\"scheme\":" << json(encodings[static_cast<unsigned>(scheme->scheme)]) << ",\"range\":";
      range(out, scheme->origin);
      out << '}';
    }
    if (ccsid) {
      out << ",\"ccsid\":{\"number\":" << ccsid->number << ",\"range\":";
      range(out, ccsid->origin);
      out << '}';
    }
  };
  const auto write = [&](std::string_view key, const auto &entry, auto value) {
    if (!entry) return;
    out << ',' << json(key) << ":{\"value\":";
    value(entry->value);
    out << ",\"range\":";
    range(out, entry->origin);
    out << '}';
  };
  const auto number = [&](auto value) { out << value; };
  const auto flag = [&](bool value) { out << (value ? "true" : "false"); };
  const auto enumeration = [&](auto value) { out << static_cast<unsigned>(value); };
  const auto tuning = [&](const Db2zSpaceTuning &options) {
    out << ",\"tuning\":{\"allocation\":";
    if (options.allocation) {
      out << "{\"owner\":" << json(options.allocation->owner == Db2zStorageOwner::Db2 ? "stogroup" : "vcat")
          << ",\"target\":";
      identifier(options.allocation->target);
      out << '}';
    } else {
      out << "null";
    }
    write("primaryKilobytes", options.primaryKilobytes, number);
    write("secondaryKilobytes", options.secondaryKilobytes, number);
    write("dataSetGigabytes", options.dataSetGigabytes, number);
    write("freePage", options.freePage, number);
    write("freePercent", options.freePercent, number);
    write("updateFreePercent", options.updateFreePercent, number);
    write("erase", options.erase, flag);
    write("trackMod", options.trackMod, flag);
    write("compression", options.compression, enumeration);
    write("groupCache", options.groupCache, enumeration);
    out << '}';
  };
  out << ",\"db2zStorage\":{\"name\":";
  identifier(command->name);
  out << ",\"range\":";
  range(out, command->origin);
  if (const auto *options = std::get_if<Db2zDatabaseOptions>(&command->options)) {
    out << ",\"object\":\"database\"";
    optional("storageGroup", options->storageGroup);
    optional("bufferPool", options->bufferPool);
    optional("indexBufferPool", options->indexBufferPool);
    optional("member", options->member);
    marker("workFile", options->workFile);
    encoding(options->encoding, options->ccsid);
  } else if (const auto *group = std::get_if<Db2zStorageGroupOptions>(&command->options)) {
    out << ",\"object\":\"stogroup\"";
    optional("catalog", group->catalog);
    optional("dataClass", group->dataClass);
    optional("managementClass", group->managementClass);
    optional("storageClass", group->storageClass);
    optional("keyLabel", group->keyLabel);
    volumes("volumes", group->volumes);
    volumes("addVolumes", group->addVolumes);
    volumes("removeVolumes", group->removeVolumes);
  } else {
    const auto &space = std::get<Db2zTableSpaceOptions>(command->options);
    out << ",\"object\":\"tablespace\"";
    optional("database", space.database);
    optional("bufferPool", space.bufferPool);
    encoding(space.encoding, space.ccsid);
    if (space.layout)
      out << ",\"layout\":" << json(*space.layout == Db2zSpaceLayout::Growth ? "growth" : "range");
    write("pageNumbering", space.pageNumbering, enumeration);
    write("initialPartitions", space.initialPartitions, number);
    write("maxPartitions", space.maxPartitions, number);
    write("segmentPages", space.segmentPages, number);
    write("maxRows", space.maxRows, number);
    write("insertAlgorithm", space.insertAlgorithm, number);
    write("lockMax", space.lockMax, [&](const auto &maximum) {
      if (maximum) out << *maximum;
      else out << "\"system\"";
    });
    write("lockSize", space.lockSize, enumeration);
    write("close", space.close, flag);
    write("define", space.define, flag);
    write("logged", space.logged, flag);
    write("lockPart", space.lockPart, flag);
    write("workUse", space.workUse, enumeration);
    marker("memberCluster", space.memberCluster);
    marker("dropPendingChanges", space.dropPendingChanges);
    tuning(space.tuning);
    if (!space.partitions.empty()) {
      out << ",\"partitions\":[";
      for (std::size_t i = 0; i < space.partitions.size(); ++i) {
        if (i) out << ',';
        const auto &partition = space.partitions[i];
        out << "{\"number\":" << partition.number.value << ",\"range\":";
        range(out, partition.number.origin);
        tuning(partition.tuning);
        out << '}';
      }
      out << ']';
    }
  }
  out << '}';
}
void db2SchemaJson(std::ostream &out, const std::shared_ptr<const Db2SchemaSetting> &setting) {
  if (!setting) return;
  out << ",\"db2Schema\":{\"kind\":" << int(setting->kind) << ",\"value\":" << json(setting->value)
      << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
template<class Qualified, class WriteName>
void oracleRoutineAlterJson(std::ostream &out, const std::optional<BasicOracleRoutineAlter<Qualified>> &alter,
                           WriteName writeName) {
  if (!alter) return;
  out << ",\"oracleRoutineAlter\":{\"object\":" << json(oracleRoutineObjectName(alter->object))
      << ",\"name\":";
  writeName(alter->name);
  out << ",\"range\":";
  range(out, alter->nameOrigin);
  out << ",\"ifExists\":" << (alter->ifExists ? "true" : "false")
      << ",\"compile\":" << (alter->compile ? "true" : "false")
      << ",\"debug\":" << (alter->debug ? "true" : "false")
      << ",\"reuseSettings\":" << (alter->reuseSettings ? "true" : "false")
      << ",\"part\":" << json(oraclePackageCompilePartName(alter->part));
  if (alter->editionable) out << ",\"editionable\":" << (*alter->editionable ? "true" : "false");
  out << ",\"settings\":";
  oracleSettingsJson(out, alter->settings);
  out << '}';
}
template<class QName, class WriteName>
void damengIdentityInsertJson(std::ostream &out, const std::optional<BasicDamengIdentityInsert<QName>> &spec,
                              WriteName writeName) {
  if (!spec) return;
  out << ",\"damengIdentityInsert\":{\"table\":";
  writeName(spec->table);
  out << ",\"enabled\":" << (spec->enabled ? "true" : "false")
      << ",\"replaceNull\":" << (spec->replaceNull ? "true" : "false")
      << ",\"range\":";
  range(out, spec->origin);
  out << "}";
}


template<class Name, class WriteName>
void athenaUnloadJson(std::ostream &out, const BasicAthenaUnload<Name> &unload, WriteName writeName) {
  out << ",\"athenaUnload\":{\"destination\":" << json(unload.destination) << ",\"destinationRange\":";
  range(out, unload.destinationOrigin);
  out << ",\"range\":";
  range(out, unload.origin);
  out << ",\"properties\":[";
  for (std::size_t i = 0; i < unload.properties.size(); ++i) {
    if (i) out << ',';
    const auto &property = unload.properties[i];
    out << "{\"name\":";
    writeName(property.name);
    out << ",\"value\":" << property.value << ",\"range\":";
    range(out, property.origin);
    out << '}';
  }
  out << "]}";
}
template<class QName, class WriteName>
void trinoSessionJson(std::ostream &out, const std::optional<BasicTrinoSession<QName>> &spec, WriteName writeName) {
  if (!spec) return;
  out << ",\"trinoSession\":{\"action\":" << json(trinoSessionActionName(spec->action)) << ",\"name\":";
  writeName(spec->name);
  if (spec->value) out << ",\"value\":" << spec->value;
  if (!spec->path.empty()) {
    out << ",\"path\":[";
    for (std::size_t index = 0; index < spec->path.size(); ++index) {
      if (index) out << ',';
      writeName(spec->path[index]);
    }
    out << ']';
  }
  if (spec->action == TrinoSessionAction::SetRole) {
    out << ",\"role\":" << json(spec->role == TrinoRoleSelection::All ? "ALL" :
        spec->role == TrinoRoleSelection::None ? "NONE" : "NAMED");
    if (!spec->roleCatalog.empty()) {
      out << ",\"roleCatalog\":";
      writeName(spec->roleCatalog);
    }
  }
  out << ",\"origin\":";
  range(out, spec->origin);
  out << '}';
}
template<class Spec, class WriteName, class WriteTarget>
void inspectionJson(std::ostream &out, const std::optional<Spec> &inspection,
                    WriteName writeName, WriteTarget writeTarget) {
  out << ",\"inspection\":";
  if (!inspection) { out << "null"; return; }
  const auto &value = *inspection;
  out << "{\"kind\":" << json(inspectionKindName(value.kind))
      << ",\"object\":" << json(inspectionObjectName(value.object))
      << ",\"scope\":" << json(value.scope == InspectionScope::Global ? "global" :
                                  value.scope == InspectionScope::Session ? "session" : "default")
      << ",\"full\":" << (value.full ? "true" : "false")
      << ",\"extended\":" << (value.extended ? "true" : "false")
      << ",\"ifNotExists\":" << (value.ifNotExists ? "true" : "false")
      << ",\"pattern\":" << value.pattern << ",\"target\":";
  writeTarget(value.target);
  out << ",\"database\":";
  if (value.database) writeName(*value.database); else out << "null";
  out << ",\"column\":";
  if (value.column) writeName(*value.column); else out << "null";
  if (value.escape) out << ",\"escape\":" << value.escape;
  if (value.jobCount) out << ",\"jobCount\":" << *value.jobCount;
  if (value.pinotTableType)
    out << ",\"pinotTableType\":" << json(*value.pinotTableType == PinotTableType::Offline ? "OFFLINE" : "REALTIME");
  doltRevisionJson(out, value.doltRevision);
  if (const auto &diagnostics = value.diagnosticOptions) {
    out << ",\"diagnosticOptions\":{\"countOnly\":" << (diagnostics->countOnly ? "true" : "false");
    if (diagnostics->count) out << ",\"count\":" << *diagnostics->count;
    if (diagnostics->offset) out << ",\"offset\":" << *diagnostics->offset;
    out << '}';
  }
  if (value.legacyReplicationTerminology) out << ",\"legacyReplicationTerminology\":true";
  if (value.replicationChannel) out << ",\"replicationChannel\":" << json(*value.replicationChannel);
  out << '}';
}
void header(std::ostream &out, const Compilation &c) {
  out << "{\"dialect\":" << json(dialectName(c.dialect))
      << ",\"dialectProfile\":" << json(dialectProfileName({c.dialect, c.options.extension}));
  if (c.options.extension == SqlExtension::OpenGauss && c.options.openGaussMode)
    out << ",\"openGaussMode\":" << json(openGaussModeName(*c.options.openGaussMode));
  out << ",\"syntaxValid\":" << (c.syntaxValid ? "true" : "false")
      << ",\"ok\":" << (c.ok() ? "true" : "false") << ",\"diagnostics\":[";
  bool comma = false;
  for (const auto &d : c.diagnostics) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"code\":" << int(d.code) << ",\"range\":";
    range(out, d.range);
    out << ",\"message\":" << json(d.message) << '}';
  }
  out << ']';
}
void order(std::ostream &out, const std::vector<OrderItem> &items) {
  out << '[';
  bool comma = false;
  for (const auto &i : items) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << i.expression
        << ",\"descending\":" << (i.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (i.explicitAscending?"true":"false")
        << ",\"nulls\":" << json(i.nulls);
    if (const auto &fill = i.clickHouseFill) {
      out << ",\"clickHouseFill\":{\"from\":" << fill->from << ",\"to\":" << fill->to
          << ",\"step\":" << fill->step << ",\"staleness\":" << fill->staleness << ",\"range\":";
      range(out, fill->origin);
      out << '}';
    }
    out << '}';
  }
  out << ']';
}
void googleSqlValueTableBegin(std::ostream &out, const GoogleSqlValueTableSyntax &syntax) {
  out << ",\"googleSqlValueTable\":{\"mode\":"
      << json(syntax.mode == GoogleSqlSelectAs::Struct ? "struct" : "value") << ",\"range\":";
  range(out, syntax.origin);
}

void sparkPartitioning(std::ostream &out, const std::shared_ptr<const SparkPartitioning> &partition) {
  if (!partition) return;
  out << ",\"sparkPartitioning\":{\"cluster\":" << (partition->cluster ? "true" : "false")
      << ",\"keys\":[";
  for (std::size_t i = 0; i < partition->keys.size(); ++i) {
    if (i) out << ',';
    out << partition->keys[i];
  }
  out << "],\"localOrder\":";
  order(out, partition->localOrder);
  out << ",\"range\":";
  range(out, partition->origin);
  out << '}';
}
void interpolationJson(std::ostream &out, const std::shared_ptr<const ClickHouseInterpolation> &value) {
  if (!value) return;
  out << ",\"clickHouseInterpolation\":{\"explicitList\":" << (value->explicitList ? "true" : "false")
      << ",\"range\":";
  range(out, value->origin);
  out << ",\"items\":[";
  bool comma = false;
  for (const auto &item : value->items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"target\":" << item.target << ",\"expression\":" << item.expression << ",\"range\":";
    range(out, item.origin);
    out << '}';
  }
  out << "]}";
}
void assignments(std::ostream &out, const std::vector<Assignment> &values) {
  out << '[';
  bool comma = false;
  for (const auto &a : values) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"targets\":";
    numbers(out, a.targets);
    out << ",\"value\":" << a.value;
    if (a.sqlServerVariable) out << ",\"sqlServerVariable\":" << a.sqlServerVariable;
    if (a.sqlServerOperation != SqlServerScalarOperator::Assign)
      out << ",\"sqlServerOperation\":" << json(sqlServerScalarOperatorName(a.sqlServerOperation));
    out << '}';
  }
  out << ']';
}
template <class Arm, class Names, class Collation>
void conflictsJson(std::ostream &out, const std::vector<Arm> &arms, Names names, Collation collation) {
  auto write = [&](const Arm &arm) {
    out << "{\"action\":" << int(arm.action) << ",\"targets\":[";
    for (std::size_t i = 0; i < arm.targets.size(); ++i) {
      if (i) out << ',';
      out << arm.targets[i].expression;
    }
    out << ']';
    names(arm);
    out << ",\"targetWhere\":" << arm.targetWhere << ",\"where\":" << arm.where
        << ",\"assignments\":";
    assignments(out, arm.assignments);
    if (arm.selectLock)
      out << ",\"selectLock\":" << json(rowLockStrengthName(*arm.selectLock));
    if (std::any_of(arm.targets.begin(), arm.targets.end(), [](const auto &target) {
          return !target.collation.empty() || target.sort != ConflictSort::Unspecified ||
              target.parenthesized || !target.operatorClass.empty();
        })) {
      out << ",\"targetModifiers\":[";
      for (std::size_t i = 0; i < arm.targets.size(); ++i) {
        if (i) out << ',';
        const auto &target = arm.targets[i];
        out << "{\"collation\":";
        collation(target.collation);
        out << ",\"sort\":" << int(target.sort) << ",\"parenthesized\":" << (target.parenthesized ? "true" : "false");
        if (!target.operatorClass.empty()) {
          out << ",\"operatorClass\":";
          collation(target.operatorClass);
          out << ",\"operatorClassOptions\":[";
          for (std::size_t n = 0; n < target.operatorClassOptions.size(); ++n) {
            if (n) out << ',';
            const auto &option = target.operatorClassOptions[n];
            out << "{\"name\":";
            collation(option.name);
            out << ",\"kind\":" << int(option.argument.kind) << ",\"argument\":" << json(option.argument.value) << '}';
          }
          out << ']';
        }
        out << '}';
      }
      out << ']';
    }
    out << '}';
  };
  // Keep the existing single-arm export for readers of IR version 1.
  out << ",\"conflict\":";
  if (arms.empty()) write(Arm{});
  else write(arms.front());
  if (arms.size() <= 1) return;
  out << ",\"conflicts\":[";
  for (std::size_t i = 0; i < arms.size(); ++i) {
    if (i) out << ',';
    write(arms[i]);
  }
  out << ']';
}
template <class Name, class WriteName>
void postgresReturningJson(std::ostream &out, const std::optional<PostgresReturning<Name>> &output,
                           WriteName writeName) {
  if (!output) return;
  out << ",\"postgresReturning\":{\"aliases\":[";
  for (std::size_t i = 0; i < output->aliases.size(); ++i) {
    if (i) out << ',';
    const auto &alias = output->aliases[i];
    out << "{\"version\":" << json(alias.version == DmlRowVersion::Old ? "old" : "new") << ",\"name\":";
    writeName(alias.name);
    out << '}';
  }
  out << "],\"origin\":";
  range(out, output->origin);
  out << '}';
}
void rows(std::ostream &out, const std::vector<std::vector<ExprId>> &values) {
  out << '[';
  bool comma = false;
  for (const auto &row : values) {
    if (comma)
      out << ',';
    comma = true;
    numbers(out, row);
  }
  out << ']';
}
template <class Branch, class Columns>
void mergeJson(std::ostream &out, ExprId on, RelationId source,
               const std::vector<Branch> &clauses,
               const std::optional<SourceRange> &db2ElseIgnore, Columns columns) {
  out << ",\"merge\":{\"on\":" << on << ",\"source\":" << source;
  if (db2ElseIgnore) {
    out << ",\"db2ElseIgnore\":";
    range(out, *db2ElseIgnore);
  }
  out << ",\"clauses\":[";
  for (std::size_t i = 0; i < clauses.size(); ++i) {
    if (i)
      out << ',';
    const auto &clause = clauses[i];
    out << "{\"match\":"
        << json(clause.match == MergeMatch::Matched ? "matched"
                : clause.match == MergeMatch::NotMatchedTarget
                    ? "notMatchedTarget"
                    : "notMatchedSource")
        << ",\"action\":"
        << json(clause.action == MergeAction::Update   ? "update"
                : clause.action == MergeAction::Delete ? "delete"
                : clause.action == MergeAction::Insert ? "insert"
                : clause.action == MergeAction::Signal ? "signal"
                                                       : "nothing")
        << ",\"condition\":" << clause.condition
        << ",\"deleteAfterUpdateWhere\":" << clause.deleteWhere
        << ",\"defaultValues\":" << (clause.defaultValues ? "true" : "false")
        << ",\"origin\":";
    range(out, clause.origin);
    db2BusinessPortionJson(out, clause.db2BusinessPortion);
    if (clause.db2Signal) {
      out << ",\"db2Signal\":{\"sqlState\":" << json(clause.db2Signal->sqlState)
          << ",\"stateOrigin\":";
      range(out, clause.db2Signal->stateOrigin);
      out << ",\"message\":" << clause.db2Signal->message << '}';
    }
    if (clause.identityOverride != IdentityOverride::None)
      out << ",\"identityOverride\":" << json(clause.identityOverride == IdentityOverride::System ? "system" : "user");
    out << ",\"columns\":";
    columns(clause.columns);
    out << ",\"values\":";
    numbers(out, clause.values);
    out << ",\"assignments\":";
    assignments(out, clause.assignments);
    out << '}';
  }
  out << "]}";
}
void sqlServerExecuteJson(std::ostream &out, const Compilation &c,
                          const std::optional<SqlServerExecute> &execute) {
  if (!execute) return;
  out << ",\"sqlServerExecute\":{\"returnStatus\":" << execute->returnStatus
      << ",\"moduleVariable\":" << execute->moduleVariable
      << ",\"recompile\":" << (execute->recompile ? "true" : "false")
      << ",\"resultSets\":" << static_cast<int>(execute->resultSets);
  if (const auto &setting = execute->babelfishRowversion) {
    const auto mode = setting->mode == BabelfishRowversionMode::Strict ? "strict"
                    : setting->mode == BabelfishRowversionMode::Ignore ? "ignore" : "unknown";
    out << ",\"babelfishRowversion\":{\"mode\":" << json(mode)
        << ",\"server\":" << (setting->serverScope ? "true" : "false") << ",\"range\":";
    range(out, setting->origin);
    out << '}';
  }
  if (const auto &sets = execute->resultDefinitions) {
    out << ",\"resultDefinitions\":[";
    for (std::size_t i = 0; i < sets->size(); ++i) {
      if (i) out << ',';
      const auto &definition = sets->at(i);
      out << "{\"range\":";
      range(out, definition.origin);
      if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
        out << ",\"columns\":[";
        for (std::size_t j = 0; j < columns->size(); ++j) {
          if (j) out << ',';
          const auto &column = columns->at(j);
          out << "{\"name\":" << json(column.name) << ",\"type\":";
          dumpTypeSpec(out, c, column.type);
          if (column.collation) out << ",\"collation\":" << json(*column.collation);
          if (column.nullable) out << ",\"nullable\":" << (*column.nullable ? "true" : "false");
          out << '}';
        }
        out << ']';
      } else if (const auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
        out << (reference->kind == SqlServerResultReference::Kind::Object ? ",\"object\":" : ",\"tableType\":");
        strings(out, reference->name);
      } else {
        out << ",\"xml\":true";
      }
      out << '}';
    }
    out << ']';
  }
  if (execute->dynamic) {
    const auto &dynamic = *execute->dynamic;
    out << ",\"dynamic\":{\"command\":";
    numbers(out, dynamic.command);
    out << ",\"principalKind\":" << int(dynamic.principalKind)
        << ",\"principal\":" << dynamic.principal;
    if (dynamic.linkedServer) {
      out << ",\"linkedServer\":";
      out << json(*dynamic.linkedServer);
    }
    out << '}';
  }
  if (const auto &system = execute->spExecuteSql) {
    out << ",\"spExecuteSql\":{\"statement\":" << system->statement
        << ",\"declarations\":" << system->declarations
        << ",\"parametersKnown\":" << (system->parametersKnown ? "true" : "false")
        << ",\"parameters\":[";
    bool comma = false;
    for (const auto &parameter : system->parameters) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":" << json(parameter.name) << ",\"type\":" << json(parameter.typeName)
          << ",\"output\":" << (parameter.output ? "true" : "false")
          << ",\"readOnly\":" << (parameter.readOnly ? "true" : "false")
          << ",\"hasDefault\":" << (parameter.hasDefault ? "true" : "false") << '}';
    }
    out << ']';
    if (!system->bindings.empty()) {
      out << ",\"bindings\":[";
      for (std::size_t i = 0; i < system->bindings.size(); ++i) {
        if (i) out << ',';
        const auto &binding = system->bindings[i];
        out << "{\"parameter\":" << binding.parameter << ",\"value\":" << binding.value
            << ",\"output\":" << (binding.output ? "true" : "false") << '}';
      }
      out << ']';
    }
    out << '}';
  }
  if (const auto &batch = execute->embeddedBatch) {
    out << ",\"embeddedBatch\":{\"resultCountKnown\":" << (batch->resultCountKnown ? "true" : "false")
        << ",\"resultSets\":[";
    for (std::size_t i = 0; i < batch->resultSets.size(); ++i) {
      if (i) out << ',';
      const auto &set = *batch->resultSets[i];
      out << "{\"arityKnown\":" << (set.arityKnown ? "true" : "false") << ",\"columns\":[";
      for (std::size_t j = 0; j < set.columns.size(); ++j) {
        if (j) out << ',';
        const auto &column = set.columns[j];
        out << "{\"name\":" << json(column.name) << ",\"valueType\":" << static_cast<int>(column.type);
        if (column.sqlType) {
          out << ",\"type\":";
          sqlTypeJson(out, *column.sqlType);
        }
        out << '}';
      }
      out << "]}";
    }
    out << "],\"advisories\":[";
    for (std::size_t i = 0; i < batch->advisories.size(); ++i) {
      if (i) out << ',';
      const auto &advisory = batch->advisories[i];
      out << "{\"message\":" << json(advisory.message) << ",\"range\":";
      range(out, advisory.range);
      out << '}';
    }
    out << "]}";
  }
  out << '}';
}
void synapseCompatibilityJson(std::ostream &out, const std::optional<SynapseCompatibility> &setting) {
  if (!setting) return;
  out << ",\"synapseCompatibility\":{\"level\":" << setting->level << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}

void drillFileReadJson(std::ostream &out, const Compilation &c, const std::shared_ptr<const DrillFileRead> &read) {
  if (!read) return;
  const auto options = [&](const auto &list) {
    out << '[';
    for (std::size_t index = 0; index < list.size(); ++index) {
      if (index) out << ',';
      const auto &option = list[index];
      out << "{\"name\":" << json(option.name) << ",\"value\":" << json(option.value)
          << ",\"kind\":" << int(option.kind) << ",\"range\":";
      range(out, option.valueOrigin);
      out << '}';
    }
    out << ']';
  };
  const char *schema = read->schemaKind == DrillFileRead::SchemaKind::Inline ? "inline" :
                       read->schemaKind == DrillFileRead::SchemaKind::Path ? "path" : "none";
  out << ",\"drillFileRead\":{\"schema\":" << json(schema) << ",\"strict\":" << (read->strict ? "true" : "false")
      << ",\"options\":";
  options(read->options);
  out << ",\"properties\":";
  options(read->schemaProperties);
  out << ",\"fields\":[";
  for (std::size_t index = 0; index < read->fields.size(); ++index) {
    if (index) out << ',';
    const auto &field = read->fields[index];
    out << "{\"name\":" << json(field.name) << ",\"notNull\":" << (field.notNull ? "true" : "false")
        << ",\"type\":";
    dumpTypeSpec(out, c, *field.type);
    if (field.format) out << ",\"format\":" << json(*field.format);
    if (field.defaultValue) out << ",\"default\":" << json(*field.defaultValue);
    out << ",\"properties\":";
    options(field.properties);
    out << ",\"range\":";
    range(out, field.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, read->origin);
  out << '}';
}

template <class Qualified, class Print>
void drillCommandJson(std::ostream &out, const std::optional<BasicDrillCommand<Qualified>> &command, Print writeNames) {
  if (!command) return;
  constexpr const char *kinds[]{"use", "show-files", "show-tables", "show-schemas", "quoting"};
  out << ",\"drillCommand\":{\"kind\":" << json(kinds[static_cast<std::size_t>(command->kind)])
      << ",\"workspace\":";
  writeNames(command->workspace);
  if (command->pattern) out << ",\"pattern\":" << json(*command->pattern);
  if (const auto &quoting = command->quoting) {
    out << ",\"quoting\":{\"scope\":" << json(quoting->system ? "system" : "session")
        << ",\"mode\":";
    if (quoting->value) out << json(drillQuoteName(*quoting->value));
    else out << "null";
    out << '}';
  }
  out << ",\"range\":";
  range(out, command->origin);
  out << '}';
}
template <class Qualified>
void ydbDeclarationJson(std::ostream &out, const Compilation &c,
                        const std::optional<BasicYdbDeclaration<Qualified>> &declaration) {
  if (!declaration) return;
  out << ",\"ydbDeclaration\":{\"name\":" << json(declaration->name) << ",\"type\":";
  dumpTypeSpec(out, c, declaration->type);
  out << ",\"optional\":" << (declaration->optional ? "true" : "false");
  out << ",\"nameRange\":";
  range(out, declaration->nameOrigin);
  out << '}';
}
template <class Command, class WriteTable, class WriteColumns>
void netezzaMaintenanceJson(std::ostream &out, const Command &command,
                            WriteTable table, WriteColumns columns) {
  if (!command) return;
  out << ",\"netezzaMaintenance\":{\"table\":";
  table(command->table);
  out << ",\"columns\":";
  columns(command->columns);
  if (command->groom) {
    constexpr const char *modes[]{"default", "records-ready", "records-all", "pages-all", "pages-start", "versions"};
    out << ",\"groom\":" << json(modes[static_cast<std::size_t>(*command->groom)]);
  }
  if (command->reclaim) {
    constexpr const char *modes[]{"none", "default", "named"};
    out << ",\"reclaim\":" << json(modes[static_cast<std::size_t>(*command->reclaim)]);
    if (*command->reclaim == NetezzaReclaimMode::Named) out << ",\"backupSet\":" << json(command->backupSet);
  }
  out << ",\"range\":";
  range(out, command->origin);
  out << '}';
}
void ksqlDurationJson(std::ostream &out, const char *field, const KsqlDuration &value) {
  constexpr const char *units[]{"millisecond", "second", "minute", "hour", "day"};
  out << ',' << json(field) << ":{\"value\":" << value.value << ",\"unit\":"
      << json(units[static_cast<std::size_t>(value.unit)]) << ",\"range\":";
  range(out, value.origin);
  out << '}';
}
void ksqlJoinJson(std::ostream &out, const std::shared_ptr<const KsqlJoinWindow> &window) {
  if (!window) return;
  out << ",\"ksqlWithin\":{\"asymmetric\":" << (window->asymmetric ? "true" : "false");
  ksqlDurationJson(out, "before", window->before);
  ksqlDurationJson(out, "after", window->after);
  if (window->grace) ksqlDurationJson(out, "grace", *window->grace);
  out << ",\"range\":";
  range(out, window->origin);
  out << '}';
}
void ksqlQueryJson(std::ostream &out, const std::optional<KsqlQuery> &query) {
  if (!query) return;
  constexpr const char *modes[]{"pull", "changes", "final"};
  out << ",\"ksqlQuery\":{\"emit\":" << json(modes[static_cast<std::size_t>(query->emission)]);
  if (query->emission != KsqlEmitMode::Pull) {
    out << ",\"emitRange\":";
    range(out, query->emitOrigin);
  }
  if (query->partition) {
    out << ",\"partition\":{\"keys\":[";
    bool comma = false;
    for (const auto key : query->partition->keys) {
      if (comma) out << ',';
      comma = true;
      out << key;
    }
    out << "],\"range\":";
    range(out, query->partition->origin);
    out << '}';
  }
  if (query->window) {
    const auto &window = *query->window;
    constexpr const char *kinds[]{"tumbling", "hopping", "session"};
    out << ",\"window\":{\"kind\":" << json(kinds[static_cast<std::size_t>(window.kind)]);
    if (window.name) out << ",\"name\":" << json(*window.name);
    ksqlDurationJson(out, "size", window.size);
    if (window.advance) ksqlDurationJson(out, "advance", *window.advance);
    if (window.retention) ksqlDurationJson(out, "retention", *window.retention);
    if (window.grace) ksqlDurationJson(out, "grace", *window.grace);
    out << ",\"range\":";
    range(out, window.origin);
    out << '}';
  }
  out << '}';
}
template <class StatementType, class WriteQualified, class WriteColumn>
void sqlAnywhereJson(std::ostream &out, const Compilation &c, const StatementType &statement,
                     WriteQualified writeQualified, WriteColumn writeColumn) {
  if (statement.sqlAnywhereStartAt) out << ",\"sqlAnywhereStartAt\":" << statement.sqlAnywhereStartAt;
  if (statement.sqlAnywhereSetting) {
    const auto &setting = *statement.sqlAnywhereSetting;
    constexpr const char *kinds[]{"quoted-identifier", "reserved-keywords", "non-keywords"};
    out << ",\"sqlAnywhereSetting\":{\"kind\":" << json(kinds[static_cast<std::size_t>(setting.kind)])
        << ",\"temporary\":" << (setting.temporary ? "true" : "false")
        << ",\"public\":" << (setting.publicScope ? "true" : "false");
    if (setting.value) out << ",\"value\":" << json(*setting.value);
    out << ",\"range\":";
    range(out, setting.origin);
    out << '}';
  }
  if (statement.sqlAnywhereVariable) {
    const auto &variable = *statement.sqlAnywhereVariable;
    constexpr const char *actions[]{"create", "drop", "assign"};
    out << ",\"sqlAnywhereVariable\":{\"action\":" << json(actions[static_cast<std::size_t>(variable.action)])
        << ",\"name\":";
    writeQualified(variable.name);
    if (variable.type) {
      out << ",\"type\":";
      dumpTypeSpec(out, c, *variable.type);
    }
    out << ",\"database\":" << (variable.database ? "true" : "false")
        << ",\"replace\":" << (variable.replace ? "true" : "false")
        << ",\"existenceGuard\":" << (variable.existenceGuard ? "true" : "false")
        << ",\"range\":";
    range(out, variable.origin);
    out << '}';
  }
  if (statement.sqlAnywhereCursor) {
    const auto &cursor = *statement.sqlAnywhereCursor;
    constexpr const char *modes[]{"read-only", "update", "lock", "values", "timestamp", "columns"};
    out << ",\"sqlAnywhereCursor\":{\"mode\":" << json(modes[static_cast<std::size_t>(cursor.mode)])
        << ",\"columns\":[";
    bool comma = false;
    for (const auto &column : cursor.columns) {
      if (comma) out << ',';
      comma = true;
      writeColumn(column);
    }
    out << "],\"range\":";
    range(out, cursor.origin);
    out << '}';
  }
}
void syntaxDml(std::ostream &out, const Compilation &c, const Statement &s) {
  if (s.couchbaseInsert) couchbaseInsertJson(out, *s.couchbaseInsert);
  couchbaseUpdateJson(out, s.couchbaseUpdates);
  couchbaseProjectionJson(out, s.couchbaseReturning, "couchbaseReturning");
  if (s.firebirdUpsert) {
    out << ",\"firebirdUpsert\":{\"matching\":";
    names(out, c, s.firebirdUpsert->matching);
    out << ",\"range\":";
    range(out, s.firebirdUpsert->origin);
    out << '}';
  }
  if (s.firebirdReturning) {
    out << ",\"firebirdReturning\":";
    range(out, *s.firebirdReturning);
  }
  if (s.h2Replace) { out << ",\"h2Replace\":"; range(out, *s.h2Replace); }
  if (s.h2MergeKeys) {
    out << ",\"h2MergeKeys\":";
    names(out, c, *s.h2MergeKeys);
  } else if (s.kind == StatementKind::Merge)
    mergeJson(out, s.mergeOn, s.from, s.mergeClauses, s.db2MergeElseIgnore,
              [&](const auto &columns) { names(out, c, columns); });
  out << ",\"routine\":";
  names(out, c, s.routine);
  out << ",\"arguments\":";
  numbers(out, s.arguments);
  sqlServerExecuteJson(out, c, s.sqlServerExecute);
  out << ",\"target\":";
  if (s.target) {
    out << "{\"name\":";
    names(out, c, s.target->name);
    oracleDatabaseLinkReferenceJson(out, s.target->oracleDatabaseLink);
    informixLocationJson(out, s.target->informixLocation, [&](const auto &n) { names(out, c, {n}); });
    couchbaseSourceJson(out, s.target->couchbaseSource, [&](const auto &name) { namePartJson(out, c, name); });
    out << ",\"alias\":";
    alias(out, c, s.target->alias);
    out << ",\"inheritance\":" << int(s.target->inheritance);
    if (!s.target->partitionSelection.empty()) {
      out << ",\"partitionSelection\":";
      names(out, c, s.target->partitionSelection);
    }
    indexHintsJson(out, s.target->indexHints, [&](const auto &entries) { names(out, c, entries); });
    sqlServerHintsJson(out, s.target->sqlServerHints, [&](const auto &entry) { alias(out, c, entry); },
                       [&](const auto &entries) { names(out, c, entries); });
    out << '}';
  } else
    out << "null";
  out << ",\"columns\":";
  names(out, c, s.columns);
  out << ",\"insertSource\":" << int(s.insertSource)
      << ",\"replaceExisting\":" << (s.replaceExisting ? "true" : "false")
      << ",\"source\":" << s.source;
  nativeUpsertJson(out, s.nativeUpsert);
  synapseCompatibilityJson(out, s.synapseCompatibility);
  drillCommandJson(out, s.drillCommand, [&](const auto &parts) { names(out, c, parts); });
  ydbDeclarationJson(out, c, s.ydbDeclaration);
  if (s.cockroachUpsert) {
    out << ",\"cockroachUpsert\":";
    range(out, *s.cockroachUpsert);
  }
  if (s.cockroachReturningNothing) {
    out << ",\"cockroachReturningNothing\":";
    range(out, *s.cockroachReturningNothing);
  }
  if (s.identityOverride != IdentityOverride::None)
    out << ",\"identityOverride\":" << json(s.identityOverride == IdentityOverride::System ? "system" : "user");
  out << ",\"rows\":";
  rows(out, s.rows);
  out << ",\"assignments\":";
  assignments(out, s.assignments);
  out << ",\"returning\":[";
  bool comma = false;
  for (const auto &p : s.returning) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":";
    alias(out, c, p.alias);
    out << '}';
  }
  out << "],\"returningInto\":";
  numbers(out, s.returningInto);
  if (s.oracleBulkReturning) out << ",\"oracleBulkReturning\":true";
  if (!s.oracleBulkSelectInto.empty()) {
    out << ",\"oracleBulkSelectInto\":";
    numbers(out, s.oracleBulkSelectInto);
  }
  postgresReturningJson(out, s.postgresReturning, [&](const NamePart &part) { names(out, c, {part}); });
  if (s.outputInto) {
    const auto &sink=*s.outputInto;
    out << ",\"outputInto\":{\"table\":";
    names(out,c,sink.table);
    out << ",\"tableVariable\":" << json(sink.tableVariable) << ",\"columns\":";
    names(out,c,sink.columns);
    out << ",\"projections\":[";
    for (std::size_t i=0;i<sink.projections.size();++i) {
      if (i) out << ',';
      out << "{\"expression\":" << sink.projections[i].expression << ",\"alias\":";
      alias(out,c,sink.projections[i].alias);
      out << '}';
    }
    out << "]}";
  }
  out << ",\"modifiers\":";
  strings(out, s.modifiers);
  if (s.mySqlDelayed) { out << ",\"mySqlDelayed\":"; range(out, *s.mySqlDelayed); }
  out << ",\"deleteTargets\":[";
  comma = false;
  for (const auto &target : s.deleteTargets) {
    if (comma)
      out << ',';
    comma = true;
    names(out, c, target);
  }
  out << ']';
  conflictsJson(out, s.conflicts, [&](const ConflictClause &arm) {
    out << ",\"constraint\":";
    alias(out, c, arm.constraint);
    out << ",\"rowAlias\":";
    alias(out, c, arm.rowAlias);
    out << ",\"columnAliases\":";
    names(out, c, arm.columnAliases);
  }, [&](const QualifiedName &collation) { names(out, c, collation); });
  out << ",\"from\":" << s.from << ",\"relations\":[";
  comma = false;
  for (const auto &r : s.relations) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"left\":" << r.left << ",\"right\":" << r.right
        << ",\"table\":" << r.table << ",\"join\":" << int(r.join)
        << ",\"on\":" << r.condition
        << ",\"natural\":" << (r.natural ? "true" : "false")
        << ",\"lateral\":" << (r.lateral ? "true" : "false")
        << ",\"implicitLateral\":" << (r.implicitLateral ? "true" : "false")
        << ",\"comma\":" << (r.comma?"true":"false")
        << ",\"fixedOrder\":" << (r.fixedOrder ? "true" : "false") << ",\"using\":";
    names(out, c, r.usingColumns);
    ksqlJoinJson(out, r.ksqlJoinWindow);
    questDbTimeJoinJson(out, r.questDbTimeJoin, [&](const auto &name) { return c.ast.identifier(name.identifier); });
    out << '}';
  }
  out << ']';
}
void modelDml(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  if (m.couchbaseInsert) couchbaseInsertJson(out, *m.couchbaseInsert);
  couchbaseUpdateJson(out, m.couchbaseUpdates);
  couchbaseProjectionJson(out, m.couchbaseReturning, "couchbaseReturning");
  if (m.firebirdUpsert) {
    out << ",\"firebirdUpsert\":{\"matching\":";
    strings(out, m.firebirdUpsert->matching);
    out << ",\"range\":";
    range(out, m.firebirdUpsert->origin);
    out << '}';
  }
  if (m.firebirdReturning) {
    out << ",\"firebirdReturning\":";
    range(out, *m.firebirdReturning);
  }
  if (m.h2Replace) { out << ",\"h2Replace\":"; range(out, *m.h2Replace); }
  if (m.h2MergeKeys) {
    out << ",\"h2MergeKeys\":";
    strings(out, *m.h2MergeKeys);
  } else if (m.kind == StatementKind::Merge)
    mergeJson(out, m.mergeOn, m.sourceFrom, m.mergeClauses, m.db2MergeElseIgnore,
              [&](const auto &columns) { strings(out, columns); });

  out << ",\"routine\":";
  strings(out, m.routine);
  if (const auto &invocation = m.oracleCollectionProcedure) {
    if (const auto *method = oracleCollectionMethodSpec(invocation->method))
      out << ",\"oracleCollectionProcedure\":{\"method\":" << json(method->name)
          << ",\"receiver\":" << invocation->receiver << '}';
  }
  out << ",\"arguments\":";
  numbers(out, m.arguments);
  sqlServerExecuteJson(out, c, m.sqlServerExecute);
  out << ",\"target\":";
  if (m.target) {
    out << "{\"name\":";
    strings(out, m.target->name);
    couchbaseSourceJson(out, m.target->couchbaseSource, [&](const auto &name) { out << json(name); });
    out << ",\"alias\":" << json(m.target->alias)
        << ",\"inheritance\":" << int(m.target->inheritance);
    indexHintsJson(out, m.target->indexHints, [&](const auto &entries) { strings(out, entries); });
    sqlServerHintsJson(out, m.target->sqlServerHints, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &entries) { strings(out, entries); });
    out << '}';
  } else
    out << "null";
  out << ",\"targetReference\":";
  if (m.targetReference) {
    out << "{\"name\":";
    strings(out, m.targetReference->name);
    oracleDatabaseLinkReferenceJson(out, m.targetReference->oracleDatabaseLink);
    informixLocationJson(out, m.targetReference->informixLocation, [&](const auto &n) { out << json(n); });
    out << ",\"alias\":" << json(m.targetReference->alias)
        << ",\"inheritance\":" << int(m.targetReference->inheritance);
    indexHintsJson(out, m.targetReference->indexHints, [&](const auto &entries) { strings(out, entries); });
    sqlServerHintsJson(out, m.targetReference->sqlServerHints, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &entries) { strings(out, entries); });
    out << '}';
  } else
    out << "null";
  out << ",\"targetTable\":";
  if (m.targetTable)
    out << *m.targetTable;
  else
    out << "null";
  out << ",\"columns\":";
  strings(out, m.columns);
  out << ",\"insertSource\":" << int(m.insertSource)
      << ",\"replaceExisting\":" << (m.replaceExisting ? "true" : "false")
      << ",\"source\":" << m.source;
  nativeUpsertJson(out, m.nativeUpsert);
  synapseCompatibilityJson(out, m.synapseCompatibility);
  drillCommandJson(out, m.drillCommand, [&](const auto &parts) { strings(out, parts); });
  ydbDeclarationJson(out, c, m.ydbDeclaration);
  if (m.cockroachUpsert) {
    out << ",\"cockroachUpsert\":";
    range(out, *m.cockroachUpsert);
  }
  if (m.cockroachReturningNothing) {
    out << ",\"cockroachReturningNothing\":";
    range(out, *m.cockroachReturningNothing);
  }
  if (m.identityOverride != IdentityOverride::None)
    out << ",\"identityOverride\":" << json(m.identityOverride == IdentityOverride::System ? "system" : "user");
  out << ",\"rows\":";
  rows(out, m.rows);
  out << ",\"assignments\":";
  assignments(out, m.assignments);
  out << ",\"returning\":[";
  bool comma = false;
  for (const auto &p : m.returning) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":" << json(p.alias)
        << '}';
  }
  out << "],\"returningInto\":";
  numbers(out, m.returningInto);
  if (m.oracleBulkReturning) out << ",\"oracleBulkReturning\":true";
  if (!m.oracleBulkSelectInto.empty()) {
    out << ",\"oracleBulkSelectInto\":";
    numbers(out, m.oracleBulkSelectInto);
  }
  postgresReturningJson(out, m.postgresReturning, [&](const std::string &name) { out << json(name); });
  if (m.outputInto) {
    const auto &sink=*m.outputInto;
    out << ",\"outputInto\":{\"table\":";
    strings(out,sink.table);
    out << ",\"tableVariable\":" << json(sink.tableVariable) << ",\"columns\":";
    strings(out,sink.columns);
    out << ",\"projections\":[";
    for (std::size_t i=0;i<sink.projections.size();++i) {
      if (i) out << ',';
      out << "{\"expression\":" << sink.projections[i].expression
          << ",\"alias\":" << json(sink.projections[i].alias) << '}';
    }
    out << "]}";
  }
  out << ",\"modifiers\":";
  strings(out, m.modifiers);
  if (m.mySqlDelayed) { out << ",\"mySqlDelayed\":"; range(out, *m.mySqlDelayed); }
  out << ",\"deleteTargets\":[";
  comma = false;
  for (const auto &target : m.deleteTargets) {
    if (comma)
      out << ',';
    comma = true;
    strings(out, target);
  }
  out << ']';
  conflictsJson(out, m.conflicts, [&](const ModelConflict &arm) {
    out << ",\"constraint\":" << json(arm.constraint) << ",\"rowAlias\":" << json(arm.rowAlias)
        << ",\"columnAliases\":";
    strings(out, arm.columnAliases);
    out << ",\"incomingTable\":";
    if (arm.incomingTable) out << *arm.incomingTable;
    else out << "null";
  }, [&](const std::vector<std::string> &collation) { strings(out, collation); });
  out << ",\"sourceFrom\":" << m.sourceFrom << ",\"from\":" << m.from
      << ",\"relations\":[";
  comma = false;
  for (const auto &r : m.relations) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"left\":" << r.left << ",\"right\":" << r.right
        << ",\"table\":" << r.table << ",\"join\":" << int(r.join)
        << ",\"on\":" << r.condition
        << ",\"natural\":" << (r.natural ? "true" : "false")
        << ",\"lateral\":" << (r.lateral ? "true" : "false")
        << ",\"implicitLateral\":" << (r.implicitLateral ? "true" : "false")
        << ",\"comma\":" << (r.comma?"true":"false")
        << ",\"fixedOrder\":" << (r.fixedOrder ? "true" : "false") << ",\"using\":";
    strings(out, r.usingColumns);
    ksqlJoinJson(out, r.ksqlJoinWindow);
    questDbTimeJoinJson(out, r.questDbTimeJoin, [](const auto &name) -> const auto & { return name; });
    out << '}';
  }
  out << ']';
}
void sqlServerAssignmentJson(std::ostream &out, const SqlServerScalarAssignment &assignment, ExprId value) {
  out << ",\"sqlServerScalarAssignment\":{\"name\":" << json(assignment.variable.name)
      << ",\"operator\":" << json(sqlServerScalarOperatorName(assignment.operation)) << ",\"range\":";
  range(out, assignment.variable.origin);
  out << ",\"value\":" << value << '}';
}
template<class Statement, class Name>
void sqlServerScalarsJson(std::ostream &out, const Compilation &c, const Statement &statement, Name name) {
  if (statement.sqlServerScalarDeclarations) {
    out << ",\"sqlServerScalarDeclarations\":[";
    for (std::size_t i = 0; i < statement.sqlServerScalarDeclarations->size(); ++i) {
      if (i) out << ',';
      const auto &declaration = (*statement.sqlServerScalarDeclarations)[i];
      const auto &variable = name(declaration);
      out << "{\"name\":" << json(variable.name) << ",\"range\":";
      range(out, variable.origin);
      out << ",\"type\":";
      dumpTypeSpec(out, c, declaration.type);
      out << ",\"initializer\":" << statement.arguments[i] << '}';
    }
    out << ']';
  }
  if (statement.sqlServerScalarAssignment)
    sqlServerAssignmentJson(out, *statement.sqlServerScalarAssignment, statement.arguments.front());
}
template<class Name, class QName, class WriteName, class WriteQualified>
void sqlServerCursorJson(std::ostream &out, const BasicSqlServerCursor<Name, QName> &cursor,
                         QueryId source, WriteName writeName, WriteQualified writeQualified) {
  out << ",\"sqlServerCursor\":{\"action\":" << static_cast<int>(cursor.action)
      << ",\"reference\":" << static_cast<int>(cursor.reference) << ",\"name\":";
  writeName(cursor.name);
  out << ",\"scope\":" << static_cast<int>(cursor.scope) << ",\"scroll\":" << static_cast<int>(cursor.scroll)
      << ",\"storage\":" << static_cast<int>(cursor.storage) << ",\"access\":" << static_cast<int>(cursor.access)
      << ",\"tail\":" << static_cast<int>(cursor.tail) << ",\"query\":" << source;
  if (cursor.insensitive) out << ",\"insensitive\":true";
  if (cursor.isoScroll) out << ",\"isoScroll\":true";
  if (cursor.typeWarning) out << ",\"typeWarning\":true";
  if (cursor.fetch) out << ",\"direction\":" << json(pgCursorDirectionName(*cursor.fetch));
  if (cursor.offset) out << ",\"offset\":" << *cursor.offset;
  if (cursor.offsetVariable) {
    out << ",\"offsetVariable\":";
    writeName(*cursor.offsetVariable);
  }
  const auto nameList = [&](const char *field, const std::vector<Name> &list) {
    if (list.empty()) return;
    out << ',' << json(field) << ":[";
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (i) out << ',';
      writeName(list[i]);
    }
    out << ']';
  };
  nameList("destinations", cursor.destinations);
  if (!cursor.updateColumns.empty()) {
    out << ",\"updateColumns\":[";
    for (std::size_t i = 0; i < cursor.updateColumns.size(); ++i) {
      if (i) out << ',';
      writeQualified(cursor.updateColumns[i]);
    }
    out << ']';
  }
  out << '}';
}
template<class Name, class WriteName>
void postgresCursorJson(std::ostream &out, const std::shared_ptr<const BasicPgCursor<Name>> &cursor,
                        QueryId query, WriteName writeName) {
  if (!cursor) return;
  out << ",\"postgresCursor\":{\"action\":" << int(cursor->action) << ",\"name\":";
  if (cursor->action == PgCursorAction::Close && cursor->all) out << "null";
  else writeName(cursor->name);
  if (query) out << ",\"query\":" << query;
  if (cursor->hold) out << ",\"hold\":" << (*cursor->hold ? "true" : "false");
  if (cursor->count) out << ",\"count\":" << *cursor->count;
  out << ",\"scroll\":" << int(cursor->scroll)
      << ",\"sensitivity\":" << int(cursor->sensitivity)
      << ",\"direction\":" << json(pgCursorDirectionName(cursor->direction))
      << ",\"binary\":" << (cursor->binary ? "true" : "false")
      << ",\"all\":" << (cursor->all ? "true" : "false") << '}';
}
template <class Name, class Destination>
void oceanBaseExplainJson(std::ostream &out, const std::optional<BasicOceanBaseExplain<Name>> &explain,
                          QueryId query, Destination destination) {
  if (!explain) return;
  out << ",\"oceanBaseExplain\":{\"mode\":" << json(oceanBaseExplainModeName(explain->mode))
      << ",\"pretty\":" << json(oceanBaseExplainPrettyName(explain->pretty)) << ",\"query\":" << query;
  if (!explain->into.empty()) {
    out << ",\"into\":";
    destination(explain->into);
  }
  if (explain->statementId) out << ",\"statementId\":" << json(*explain->statementId);
  out << '}';
}

template <class Name, class NameWriter>
void damengExplainJson(std::ostream &out, const std::optional<BasicDamengExplain<Name>> &explain,
                       QueryId source, NameWriter printName) {
  if (!explain) return;
  out << ",\"damengExplain\":{\"structured\":" << (explain->structured ? "true" : "false")
      << ",\"query\":" << source << ",\"range\":";
  range(out, explain->origin);
  if (explain->planName) {
    out << ",\"planName\":";
    printName(*explain->planName);
  }
  out << '}';
}

void trinoExplainJson(std::ostream &out, const std::optional<TrinoExplain> &explain, QueryId query) {
  if (!explain) return;
  out << ",\"trinoExplain\":{\"query\":" << query
      << ",\"analyze\":" << (explain->analyze ? "true" : "false")
      << ",\"verbose\":" << (explain->verbose ? "true" : "false") << ",\"options\":[";
  bool comma = false;
  for (const auto &option : explain->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(std::holds_alternative<TrinoExplainType>(option.value) ? "TYPE" : "FORMAT")
        << ",\"value\":" << json(trinoExplainOptionName(option.value)) << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, explain->origin);
  out << '}';
}

void cockroachExplainJson(std::ostream &out, const std::optional<CockroachExplain> &explain, QueryId query) {
  if (!explain) return;
  const auto mode = cockroachExplainModeName(explain->mode);
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze ? "true" : "false")
      << ",\"mode\":" << json(mode.empty() ? "PLAN" : mode) << ",\"flags\":[";
  bool comma = false;
  for (const auto flag : cockroachExplainFlagNames(*explain)) {
    if (comma) out << ',';
    comma = true;
    out << json(flag);
  }
  out << "]}";
}
void tiDbExplainJson(std::ostream &out, const std::optional<TiDbExplain> &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze ? "true" : "false");
  if (explain->format) out << ",\"format\":" << json(tiDbExplainFormatName(*explain->format));
  if (explain->connection) out << ",\"connection\":" << json(std::to_string(*explain->connection));
  out << '}';
}
void tiDbAdvisorJson(std::ostream &out, const std::shared_ptr<const TiDbIndexAdvisor> &advisor) {
  if (!advisor) return;
  out << ",\"indexAdvisor\":{\"action\":" << json(tiDbAdvisorActionName(advisor->action));
  if (advisor->queryText) out << ",\"queryText\":" << advisor->queryText;
  out << ",\"options\":[";
  bool comma = false;
  for (const auto &option : advisor->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(tiDbAdvisorOptionName(option.kind)) << ",\"value\":";
    if (const auto *duration = std::get_if<std::string>(&option.value)) out << json(*duration);
    else out << json(std::to_string(std::get<std::uint64_t>(option.value)));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
void fabricWarehouseSnapshotJson(std::ostream &out, const std::shared_ptr<const FabricWarehouseSnapshot> &snapshot) {
  if (!snapshot) return;
  out << ",\"fabricWarehouseSnapshot\":{\"utcTimestamp\":" << json(snapshot->utcTimestamp)
      << ",\"range\":";
  range(out, snapshot->origin);
  out << ",\"timestampRange\":";
  range(out, snapshot->timestampOrigin);
  out << '}';
}

void h2ModeJson(std::ostream &out, const std::optional<SqlExtension> &active,
                const std::optional<H2ModeSetting> &setting, SqlExtension original) {
  if (active && *active != original)
    out << ",\"h2ActiveMode\":" << json(h2ModeName(*active));
  if (setting)
    out << ",\"h2SetMode\":{\"mode\":" << json(h2ModeName(setting->extension))
        << ",\"begin\":" << setting->origin.begin << ",\"end\":" << setting->origin.end << '}';
}
template<class Name, class WriteName>
void mysqlNdbDiskJson(std::ostream &out, const std::shared_ptr<const BasicMySqlNdbDiskCommand<Name>> &disk,
                     WriteName name) {
  if (!disk) return;
  out << ",\"mysqlNdbDisk\":{\"object\":"
      << json(disk->object == MySqlNdbStorageObject::LogfileGroup ? "logfileGroup" : "tablespace")
      << ",\"operation\":" << json(statementKindName(disk->operation)) << ",\"name\":";
  name(disk->name);
  out << ",\"nameRange\":";
  range(out, disk->nameOrigin);
  if (disk->file) {
    out << ",\"file\":" << json(*disk->file) << ",\"fileRange\":";
    range(out, disk->fileOrigin);
  }
  if (disk->logfileGroup) {
    out << ",\"logfileGroup\":";
    name(*disk->logfileGroup);
    out << ",\"logfileGroupRange\":";
    range(out, disk->logfileGroupOrigin);
  }
  if (disk->engine) out << ",\"engine\":" << json(*disk->engine);
  if (disk->comment) out << ",\"comment\":" << json(*disk->comment);
  if (disk->dropFile) out << ",\"dropFile\":true";
  if (disk->wait) out << ",\"wait\":true";
  out << ",\"parameters\":[";
  bool comma = false;
  for (const auto &parameter : disk->parameters) {
    if (comma) out << ',';
    comma = true;
    out << "{\"option\":" << json(mySqlNdbStorageOptionName(parameter.kind))
        << ",\"value\":" << json(std::to_string(parameter.value)) << ",\"range\":";
    range(out, parameter.origin);
    out << '}';
  }
  out << "]}";
}
void h2ExplainJson(std::ostream &out, const std::optional<H2ExplainMode> &mode, QueryId query) {
  if (!mode) return;
  out << ",\"explain\":{\"query\":" << query
      << ",\"analyze\":" << (*mode == H2ExplainMode::Analyze ? "true" : "false")
      << ",\"planFor\":" << (*mode == H2ExplainMode::PlanFor ? "true" : "false") << '}';
}
void db2ExplainJson(std::ostream &out, const std::optional<Db2Explain> &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"plan\":"
      << json(explain->plan == Db2ExplainPlan::All ? "ALL"
              : explain->plan == Db2ExplainPlan::Plan ? "PLAN" : "PLAN SELECTION");
  if (explain->snapshot != Db2ExplainSnapshot::None)
    out << ",\"snapshot\":" << json(explain->snapshot == Db2ExplainSnapshot::Only ? "only" : "include");
  if (explain->reoptOnce) out << ",\"reoptOnce\":true";
  if (explain->queryNumber) out << ",\"queryNumber\":" << *explain->queryNumber;
  if (explain->queryTag) out << ",\"queryTag\":" << json(*explain->queryTag);
  out << ",\"range\":";
  range(out, explain->origin);
  out << '}';
}
void mySqlExplainJson(std::ostream &out, const std::optional<MySqlExplain> &mode, QueryId query) {
  if (!mode) return;
  out << ",\"explain\":{\"query\":" << query
      << ",\"analyze\":" << (mode->analyze ? "true" : "false");
  if (mode->format) out << ",\"format\":" << json(mySqlExplainFormatName(*mode->format));
  if (mode->connection) out << ",\"connection\":" << *mode->connection;
  if (mode->schema) out << ",\"schema\":" << json(*mode->schema);
  if (mode->intoVariable) out << ",\"intoVariable\":" << json(*mode->intoVariable);
  out << '}';
}
void explainJson(std::ostream &out, const std::shared_ptr<const PostgresExplain> &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze() ? "true" : "false")
      << ",\"options\":[";
  bool comma = false;
  for (const auto &option : explain->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(std::string(pgExplainOptionName(option.kind))) << ",\"value\":";
    if (const auto *value = std::get_if<bool>(&option.value))
      out << (*value ? "true" : "false");
    else if (const auto *format = std::get_if<PgExplainFormat>(&option.value))
      out << json(std::string(pgExplainFormatName(*format)));
    else
      out << json(std::string(pgExplainSerializeName(std::get<PgExplainSerialize>(option.value))));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
void pinotOptionsJson(std::ostream &out, std::string_view name,
                      const std::shared_ptr<const PinotQueryOptions> &options) {
  if (!options) return;
  out << ',' << json(name) << ":[";
  bool comma = false;
  for (const auto &option : *options) {
    if (comma) out << ',';
    comma = true;
    const auto *kind = option.kind == PinotOptionValue::Boolean ? "boolean" :
        option.kind == PinotOptionValue::Number ? "number" :
        option.kind == PinotOptionValue::Legacy ? "legacy" : "string";
    out << "{\"name\":" << json(option.name) << ",\"value\":" << json(option.value)
        << ",\"kind\":" << json(kind) << ",\"range\":";
    range(out, option.origin);
    out << ",\"valueRange\":";
    range(out, option.valueOrigin);
    out << '}';
  }
  out << ']';
}
template<class Spec, class WriteName>
void cubridIndexHintsJson(std::ostream &out, const std::optional<Spec> &hints, WriteName writeName) {
  if (!hints) return;
  constexpr const char *modes[]{"named", "none", "all-except"};
  constexpr const char *dispositions[]{"use", "force", "ignore", "no-table-index"};
  out << ",\"cubridIndexHints\":{\"mode\":" << json(modes[static_cast<std::size_t>(hints->mode)])
      << ",\"range\":";
  range(out, hints->origin);
  out << ",\"indexes\":[";
  bool comma = false;
  for (const auto &index : hints->indexes) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeName(index.name);
    out << ",\"disposition\":" << json(dispositions[static_cast<std::size_t>(index.disposition)]);
    if (index.keyLimit.count) out << ",\"keyLimit\":" << index.keyLimit.count;
    if (index.keyLimit.offset) out << ",\"keyOffset\":" << index.keyLimit.offset;
    out << ",\"range\":";
    range(out, index.origin);
    out << '}';
  }
  out << "]}";
}
void druidIngestionJson(std::ostream &out, const std::optional<DruidIngestion> &ingestion) {
  if (!ingestion) return;
  const auto &load = *ingestion;
  constexpr const char *modes[]{"append", "all", "filter"};
  constexpr const char *styles[]{"identifier", "literal", "floor", "time-floor"};
  out << ",\"druidIngestion\":{\"overwrite\":"
      << json(modes[static_cast<std::size_t>(load.overwrite)])
      << ",\"overwriteWhere\":" << load.overwriteWhere
      << ",\"granularity\":" << json(load.granularity)
      << ",\"granularitySyntax\":" << json(styles[static_cast<std::size_t>(load.granularitySyntax)])
      << ",\"range\":";
  range(out, load.origin);
  out << ",\"partitionRange\":";
  range(out, load.partitionOrigin);
  if (load.overwrite != DruidOverwriteMode::Append) {
    out << ",\"overwriteRange\":";
    range(out, load.overwriteOrigin);
  }
  if (!load.clusteredBy.empty()) {
    out << ",\"clusterRange\":";
    range(out, load.clusterOrigin);
  }
  if (load.overwriteIntervals) {
    out << ",\"overwriteIntervals\":[";
    bool comma = false;
    for (const auto &interval : *load.overwriteIntervals) {
      if (comma) out << ',';
      comma = true;
      out << "{\"startMillis\":" << interval.startMillis << ",\"endMillis\":" << interval.endMillis << '}';
    }
    out << ']';
  }
  out << ",\"clusteredBy\":[";
  bool comma = false;
  for (const auto &key : load.clusteredBy) {
    if (comma) out << ',';
    comma = true;
    out << "{\"expr\":" << key.expression << ",\"descending\":" << (key.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (key.explicitAscending ? "true" : "false") << '}';
  }
  out << "]}";
}
template<class Spec, class WriteName, class WriteColumn>
void multiInsertJson(std::ostream &out, const std::shared_ptr<const Spec> &insert, QueryId source,
                     WriteName writeName, WriteColumn writeColumns) {
  if (!insert) return;
  out << ",\"multiInsert\":{\"source\":" << source << ",\"first\":" << (insert->first ? "true" : "false")
      << ",\"branches\":[";
  bool comma = false;
  for (const auto &branch : insert->branches) {
    if (comma) out << ',';
    comma = true;
    out << "{\"when\":" << branch.condition << ",\"else\":" << (branch.fallback ? "true" : "false")
        << ",\"targets\":[";
    bool separator = false;
    for (const auto &target : branch.targets) {
      if (separator) out << ',';
      separator = true;
      out << "{\"table\":";
      writeName(target.table);
      out << ",\"columns\":";
      writeColumns(target.columns);
      out << ",\"values\":";
      numbers(out, target.values);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}
template<class Spec, class WriteName>
void currentOfJson(std::ostream &out, const std::optional<Spec> &cursor, WriteName writeName) {
  if (!cursor) return;
  out << ",\"currentOf\":{\"cursor\":";
  writeName(cursor->name);
  out << ",\"kind\":" << int(cursor->kind) << ",\"range\":";
  range(out, cursor->origin);
  out << '}';
}
template<class Spec, class WriteName, class WriteQualified>
void mysqlHandlerJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
                      WriteName writeName, WriteQualified writeQualified) {
  if (!command) return;
  out << ",\"mysqlHandler\":{\"action\":" << json(command->action == MySqlHandlerAction::Open ? "open"
      : command->action == MySqlHandlerAction::Read ? "read" : "close") << ",\"name\":";
  writeQualified(command->name);
  if (command->alias) {
    out << ",\"alias\":";
    writeName(*command->alias);
  }
  if (command->action == MySqlHandlerAction::Read) {
    if (command->index) {
      out << ",\"index\":";
      writeName(*command->index);
    }
    out << ",\"access\":" << json(mysqlHandlerAccess(command->access));
  }
  out << '}';
}
template<class Spec, class WriteQualified, class WriteName>
void tiDbRecoveryJson(std::ostream &out, const std::optional<Spec> &recovery,
                      WriteQualified writeQualified, WriteName writeName) {
  if (!recovery) return;
  out << ",\"tiDbRecovery\":{\"command\":" << json(tiDbRecoveryName(recovery->action))
      << ",\"historicalName\":";
  writeQualified(recovery->historicalName);
  if (recovery->newName) {
    out << ",\"newName\":";
    writeName(*recovery->newName);
  }
  if (recovery->job) out << ",\"job\":" << json(std::to_string(*recovery->job));
  out << ",\"range\":";
  range(out, recovery->origin);
  out << '}';
}
template<class Query> void cqlOptionsJson(std::ostream &out, const Query &query) {
  if (query.cqlRead) {
    const auto &read = *query.cqlRead;
    out << ",\"cqlRead\":{\"perPartitionLimit\":" << read.perPartitionLimit
        << ",\"allowFiltering\":" << (read.allowFiltering ? "true" : "false")
        << ",\"bypassCache\":" << (read.bypassCache ? "true" : "false") << '}';
  }
  if (query.cqlWrite) {
    const auto &write = *query.cqlWrite;
    out << ",\"cqlWrite\":{\"ttl\":" << write.ttl << ",\"timestamp\":" << write.timestamp
        << ",\"ifNotExists\":" << (write.ifNotExists ? "true" : "false") << '}';
  }
}
void syntaxQuery(std::ostream &out, const Compilation &c,
                 const SelectStatement &s) {
  out << "{\"kind\":" << json(statementKindName(s.kind)) << ",\"range\":";
  range(out, s.range);
  syntaxDml(out, c, s);
  tiDbRecoveryJson(out, s.tiDbRecovery, [&](const auto &n) { names(out, c, n); },
                  [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); });
  currentOfJson(out, s.currentOf, [&](const auto &n) { names(out, c, {n}); });
  pinotOptionsJson(out, "pinotOptions", s.pinotOptions);
  netezzaMaintenanceJson(out, s.netezzaMaintenance, [&](const auto &n) { names(out, c, n); },
                         [&](const auto &n) { names(out, c, n); });
  ksqlQueryJson(out, s.ksqlQuery);
  sqlAnywhereJson(out, c, s, [&](const auto &name) { names(out, c, name); },
                  [&](const auto &column) { names(out, c, {column}); });
  cubridIndexHintsJson(out, s.cubridIndexHints, [&](const auto &name) { names(out, c, name); });
  if (s.cubridOrderFilter) out << ",\"cubridOrderFilter\":" << s.cubridOrderFilter;
  druidIngestionJson(out, s.druidIngestion);
  multiInsertJson(out, s.oracleMultiInsert, s.source,
      [&](const auto &n) { names(out, c, n); }, [&](const auto &columns) { names(out, c, columns); });
  h2ExplainJson(out, s.h2Explain, s.source);
  h2ModeJson(out, s.h2ActiveMode, s.h2SetMode, c.options.extension);
  mysqlNdbDiskJson(out, s.mysqlNdbDisk,
      [&](const NamePart &name) { out << json(c.ast.identifier(name.identifier)); });
  db2ExplainJson(out, s.db2Explain, s.source);
  mySqlExplainJson(out, s.mysqlExplain, s.source);
  tiDbExplainJson(out, s.tiDbExplain, s.source);
  oceanBaseExplainJson(out, s.oceanBaseExplain, s.source, [&](const auto &name) { names(out, c, name); });
  trinoExplainJson(out, s.trinoExplain, s.source);
  damengExplainJson(out, s.damengExplain, s.source, [&](const auto &name) { namePartJson(out, c, name); });
  if (s.damengReadOnly) {
    out << ",\"damengReadOnly\":";
    range(out, *s.damengReadOnly);
  }
  cockroachExplainJson(out, s.cockroachExplain, s.source);
  tiDbAdvisorJson(out, s.tiDbIndexAdvisor);
  if (s.h2TableCall) out << ",\"h2TableCall\":true";
  explainJson(out, s.postgresExplain, s.source);
  postgresCursorJson(out, s.postgresCursor, s.source, [&](const auto &n) { names(out, c, {n}); });
  if (s.sqlServerCursor)
    sqlServerCursorJson(out, *s.sqlServerCursor, s.source, [&](const auto &n) { names(out, c, {n}); },
                        [&](const auto &q) { names(out, c, q); });
  sqlServerScalarsJson(out, c, s, [](const auto &item) -> const auto & { return item.variable; });
  inspectionJson(out, s.inspection, [&](const auto &n) { names(out, c, {n}); },
                  [&](const auto &target) { names(out, c, target); });
  couchbaseProjectionJson(out, s.couchbaseProjection);
  couchbaseBindingsJson(out, s.couchbaseBindings, [&](const auto &name) { namePartJson(out, c, name); });
  transactionJson(out, s.transaction, [&](const auto &n) { names(out, c, {n}); },
      [&](const auto &name) { names(out, c, name); });
  oracleSessionJson(out, s.oracleSession);
  db2SchemaJson(out, s.db2Schema);
  db2zStorageJson(out, s.db2zStorage);
  if (s.mariaDbDual) {
    out << ",\"mariaDbDual\":";
    range(out, *s.mariaDbDual);
  }
  if (s.db2iLabel)
    db2iLabelJson(out, *s.db2iLabel, [&](const auto &q) { names(out, c, q); },
                 [&](const auto &name) { namePartJson(out, c, name); });
  trinoSessionJson(out, s.trinoSession, [&](const auto &q) { names(out, c, q); });
  if (s.athenaUnload)
    athenaUnloadJson(out, *s.athenaUnload, [&](const NamePart &name) { out << json(c.ast.identifier(name.identifier)); });
  damengIdentityInsertJson(out, s.damengIdentityInsert, [&](const auto &q) { names(out, c, q); });
  postgresSearchPathJson(out, s.postgresSearchPath.get());
  informixDatabaseSessionJson(out, s.informixDatabaseSession);
  if (s.useSchema) out << ",\"useSchema\":" << json(c.ast.identifier(s.useSchema->identifier));
  if (s.vitessTarget) vitessTargetJson(out, *s.vitessTarget);
  if (s.vitessVSchema)
    vitessVSchemaJson(out, *s.vitessVSchema, [&](const auto &name) { namePartJson(out, c, name); },
                    [&](const auto &q) { names(out, c, q); });
  if (s.vitessShow) vitessShowJson(out, *s.vitessShow, [&](const auto &q) { names(out, c, q); });
  if (s.vitessExplain) vitessExplainJson(out, *s.vitessExplain, s.source);
  if (s.vitessSequence) vitessSequenceJson(out, *s.vitessSequence);
  if (s.vitessRows) out << ",\"vitessRows\":" << s.vitessRows;
  postgresRuntimeSettingJson(out, s.postgresRuntimeSetting.get());
  postgresRoleJson(out, s.postgresRole, [&](const auto &part) { namePartJson(out, c, part); });
  postgresEventTriggerJson(out, s.postgresEventTrigger,
                            [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); },
                            [&](const auto &n) { names(out, c, n); });
  postgresForeignDataJson(out, s.postgresForeignData,
                          [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); },
                          [&](const auto &n) { names(out, c, n); });
  oracleSynonymJson(out, s.oracleSynonym, [&](const auto &q) { names(out, c, q); });
  oracleDatabaseLinkJson(out, s.oracleDatabaseLink,
                         [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); },
                         [&](const auto &n) { names(out, c, n); });
  oracleStorageJson(out, s.oracleStorage, [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); });
  postgresNotificationJson(out, s.postgresNotification, [&](const auto &part) { namePartJson(out, c, part); });
  postgresReindexJson(out, s.postgresReindex, [&](const auto &n) { names(out, c, n); });
  spannerStreamJson(out, s.spannerChangeStream, [&](const auto &n) { names(out, c, n); });
  postgresPublicationJson(out, s.postgresPublication,
      [&](const auto &n) { names(out, c, n); },
      [&](ExprId filter) { out << ",\"filterExpression\":" << filter; });
  postgresSubscriptionJson(out, s.postgresSubscription, [&](const auto &n) { names(out, c, n); });
  postgresRepackJson(out, s.postgresRepack, [&](const auto &n) { names(out, c, n); });
  postgresWalWaitJson(out, s.postgresWalWait);
  postgresExtensionJson(out, c, s.postgresExtension, [&](const auto &n) { names(out, c, n); });
  postgresPrivilegeJson(out, c, s.postgresPrivilege, [&](const auto &n) { names(out, c, n); });
  mySqlPrivilegeJson(out, s.mySqlPrivilege, [&](const auto &n) { names(out, c, n); });
  mySqlAccountManagementJson(out, s.mySqlAccount);
  mySqlReplicationJson(out, s.mySqlReplication);
  sqlServerPermissionJson(out, s.sqlServerPermission, [&](const auto &n) { names(out, c, n); });
  sqlServerSetJson(out, s.sqlServerSet);
  oraclePrivilegeJson(out, s.oraclePrivilege, [&](const auto &n) { names(out, c, n); });
  mysqlSignalJson(out, s.mysqlSignal, s.arguments);
  mysqlSetVariablesJson(out, s.mysqlSetTargets, s.arguments);
  mySqlLoadDataJson(out, s.mysqlLoadData);
  mySqlFileOutputJson(out, s.mysqlFileOutput);
  mySqlSelectIntoJson(out, s.mysqlSelectInto);
  db2PathJson(out, s.db2SetPath);
  oracleRoutineAlterJson(out, s.oracleRoutineAlter, [&](const auto &n) { names(out, c, n); });
  preparedJson(out, c, s.prepared, s.source, [&](const auto &n) { names(out, c, {n}); });
  roleJson(out, s.role);
  pragmaJson(out, s.pragma, [&](const auto &n) { names(out, c, n); });
  sqliteMaintenanceJson(out, s.sqliteMaintenance, [&](const auto &n) { names(out, c, n); });
  sqlServerStatisticsJson(out, s.sqlServerUpdateStatistics, [&](const auto &n) { names(out, c, n); });
  sqlServerStatisticsDdlJson(out, s.sqlServerCreateStatistics, s.sqlServerDropStatistics,
      [&](const auto &n) { names(out, c, n); },
      [&](const NamePart &n) { alias(out, c, n); });
  postgresStatisticsJson(out, s.postgresStatistics, [&](const auto &n) { names(out, c, n); },
                         [&](const auto &part) { alias(out, c, part); });
  rowPolicyJson(out, s.rowPolicy, s.where, [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); });
  tableLockJson(out, s.tableLock, [&](const auto &n) { names(out, c, n); },
                [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); });
  mysqlHandlerJson(out, s.mysqlHandler, [&](const auto &n) { out << json(c.ast.identifier(n.identifier)); },
                   [&](const auto &n) { names(out, c, n); });
  vacuumJson(out, s.vacuum, [&](const auto &n) { names(out, c, n); });
  triggerJson(out, s.trigger, [&](const auto &n) { names(out, c, n); });
  packageJson(out,c,s.package,[&](const auto &n){names(out,c,n);});
  copyJson(out, s.copy, [&](const auto &n) { names(out, c, n); });
  fabricCopyJson(out, s.fabricCopy, [&](const NamePart &name) { out << json(c.ast.identifier(name.identifier)); });
  sqlServerBulkInsertJson(out, s.sqlServerBulkInsert,
                         [&](const NamePart &name) { out << json(c.ast.identifier(name.identifier)); });
  out << ",\"ddl\":";
  if (s.ddl)
    dumpDdl(out, c, *s.ddl);
  else
    out << "null";
  out << ",\"distinct\":" << (s.distinct ? "true" : "false")
      << ",\"fixedJoinOrder\":" << (s.fixedJoinOrder ? "true" : "false")
      << ",\"tableQuery\":" << int(s.tableQuery)
      << ",\"valuesQuery\":" << (s.valuesQuery ? "true" : "false")
      << ",\"sqlServerValueConstructor\":" << (s.sqlServerValueConstructor ? "true" : "false")
      << ",\"recursiveWith\":" << (s.recursiveWith ? "true" : "false") << ",\"ctes\":[";
  bool comma = false;
  for (const auto &cte : s.ctes) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"name\":";
    names(out, c, {cte.name});
    out << ",\"columns\":";
    names(out, c, cte.columns);
    out << ",\"query\":" << cte.query
        << ",\"materialization\":" << int(cte.materialization);
    cteTraversalJson(out, cte, [&](const auto &entry) { alias(out, c, entry); },
                     [&](const auto &keys) { names(out, c, keys); });
    out << '}';
  }
  out << "],\"projections\":[";
  comma = false;
  for (const auto &p : s.projections) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":";
    alias(out, c, p.alias);
    if (!p.trinoWildcardAliases.empty()) {
      out << ",\"trinoWildcardAliases\":";
      names(out, c, p.trinoWildcardAliases);
    }
    if (p.sqlServerAssignment) sqlServerAssignmentJson(out, *p.sqlServerAssignment, p.expression);
    if (!p.excludedColumns.empty()) {
      out << ",\"excludedColumns\":[";
      for (std::size_t i = 0; i < p.excludedColumns.size(); ++i) {
        if (i) out << ',';
        const auto &name = p.excludedColumns[i];
        if (name.size() == 1) namePartJson(out, c, name.front());
        else names(out, c, name);
      }
      out << ']';
    }
    if (!p.replacements.empty()) {
      out << ",\"replacements\":[";
      bool first = true;
      for (const auto &replacement : p.replacements) {
        if (!first) out << ',';
        first = false;
        out << "{\"expression\":" << replacement.expression << ",\"target\":";
        namePartJson(out, c, replacement.target);
        out << ",\"targetRange\":";
        range(out, replacement.targetOrigin);
        out << '}';
      }
      out << ']';
    }
    if (!p.renames.empty()) {
      out << ",\"renames\":[";
      bool first = true;
      for (const auto &rename : p.renames) {
        if (!first) out << ',';
        first = false;
        out << "{\"source\":";
        names(out, c, rename.source);
        out << ",\"target\":";
        namePartJson(out, c, rename.target);
        out << ",\"range\":";
        range(out, rename.origin);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"tables\":[";
  comma = false;
  for (const auto &t : s.tables) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"name\":";
    names(out, c, t.name);
    couchbaseSourceJson(out, t.couchbaseSource, [&](const auto &name) { namePartJson(out, c, name); });
    drillFileReadJson(out, c, t.drillFileRead);
    if (t.xuguSubpartition) out << ",\"xuguSubpartition\":true";
    if (!t.iotDbWildcards.empty()) {
      out << ",\"iotDbWildcards\":";
      numbers(out, t.iotDbWildcards);
    }
    oracleDatabaseLinkReferenceJson(out, t.oracleDatabaseLink);
    informixLocationJson(out, t.informixLocation, [&](const auto &n) { names(out, c, {n}); });
    out << ",\"alias\":";
    alias(out, c, t.alias);
    out << ",\"columnAliases\":";
    names(out, c, t.columnAliases);
    out << ",\"join\":" << int(t.join) << ",\"on\":" << t.condition
        << ",\"query\":" << t.query << ",\"lateralLeft\":" << t.lateralLeft
        << ",\"inheritance\":" << int(t.inheritance);
    samplingJson(out,t.sampling);
    if (!t.partitionSelection.empty()) {
      out << ",\"partitionSelection\":";
      names(out, c, t.partitionSelection);
    }
    indexHintsJson(out, t.indexHints, [&](const auto &entries) { names(out, c, entries); });
    sqlServerHintsJson(out, t.sqlServerHints, [&](const auto &entry) { alias(out, c, entry); },
                       [&](const auto &entries) { names(out, c, entries); });
    clickHouseSamplingJson(out, t.clickHouseSampling);
    if (t.finalRead) out << ",\"finalRead\":true";
    rowMatchJson(out,t.rowMatch,[&](const auto &field) { names(out,c,{field}); });
    if (t.postgresFunction==PostgresRowFunction::Unnest) out << ",\"unnestFunction\":true";
    if (t.postgresFunction==PostgresRowFunction::GenerateSeries) out << ",\"postgresFunction\":\"generate_series\"";
    if (t.ordinalityColumn) {
      out << (t.postgresFunction==PostgresRowFunction::Unnest?",\"unnestOrdinality\":":",\"ordinalityColumn\":");
      alias(out,c,t.ordinalityColumn);
    }
    jsonTableJson(out, c, t.jsonTable, [&](const auto &n) { names(out, c, {n}); });
    postgresJsonTableJson(out, c, t.postgresJsonTable,
                          [&](const NamePart &n) { return c.ast.identifier(n.identifier); });
    h2RowFunctionJson(out, c, t.h2RowFunction, [&](const NamePart &name) { return c.ast.identifier(name.identifier); });
    if (t.snowflakeFlatten) snowflakeFlattenJson(out, *t.snowflakeFlatten);
    sqliteJsonWalkJson(out, t.sqliteJsonWalk);
    questDbTimestampOverrideJson(out, t.questDbTimestampOverride, [&](const auto &column) { return c.ast.identifier(column.identifier); });
    spannerChangeReadJson(out, t.spannerChangeRead);
    if (t.oracleRowSource) oracleRowSourceJson(out, *t.oracleRowSource);
    if (t.trinoUnnest) trinoUnnestJson(out, *t.trinoUnnest);
    if (t.googleSqlUnnest)
      googleSqlUnnestJson(out, *t.googleSqlUnnest, [&](const auto &part) { names(out, c, {part}); });
    if (t.redshiftSuperSource)
      redshiftSuperSourceJson(out, *t.redshiftSuperSource, [&](const auto &part) { names(out, c, {part}); });
    if (t.sparkGenerator)
      sparkGeneratorJson(out, *t.sparkGenerator, [&](const auto &name) { names(out, c, name); });
    if (t.firebirdProcedure) firebirdProcedureSourceJson(out, *t.firebirdProcedure);
    if (t.derbyTableFunction) out << ",\"derbyTableFunction\":" << t.derbyTableFunction;
    oracleFlashbackJson(out, t.oracleFlashback);
    netezzaTimeTravelJson(out, t.netezzaTimeTravel);
    snowflakeTimeTravelJson(out, t.snowflakeTimeTravel);
    hsqlDbHistoryJson(out, t.hsqlDbHistory);
    ydbIndexViewJson(out, t.ydbIndexView, [&](const auto &name) { return c.ast.identifier(name.identifier); });
    tiDbSnapshotJson(out, t.tiDbSnapshot);
    doltRevisionJson(out, t.doltRevision);
    postgresTableFunctionJson(out, c, t.postgresTableFunction, [&](const auto &n) { names(out, c, {n}); });
    sqlServerTableFunctionJson(out, c, t.sqlServerFunction, [&](const auto &n) { names(out, c, {n}); });
    pivotJson(out, t.pivot, [&](const auto &n) { names(out, c, {n}); },
             [&](const auto &n) { names(out, c, n); });
    unpivotJson(out,t.unpivot,[&](const auto &n) { names(out,c,{n}); });
    out << '}';
  }
  out << "],\"prewhere\":" << s.prewhere << ",\"where\":" << s.where
      << ",\"qualify\":" << s.qualify;
  if (s.systemTime) out << ",\"systemTime\":" << s.systemTime;
  fabricWarehouseSnapshotJson(out, s.fabricWarehouseSnapshot);
  if (s.fabricWarehouseFromFirst) out << ",\"fromFirst\":true";
  if (s.fabricWarehouseOrderAll)
    out << ",\"orderByAll\":\"" << (s.fabricWarehouseOrderAll->descending == true ? "DESC" : "ASC") << '"';
  if (s.groupByAll) out << ",\"groupByAll\":true";
  if (s.groupQuantifier)
    out << ",\"groupQuantifier\":" << json(s.groupQuantifier->value == GroupingQuantifier::All ? "all" : "distinct");
  limitByJson(out, s.limitBy);
  if (s.verticaProjectionSegmentation) out << ",\"verticaProjectionSegmentation\":" << s.verticaProjectionSegmentation;
  cqlOptionsJson(out, s);
  if (s.accessDistinctRow) out << ",\"accessDistinctRow\":true";
  if (s.irisDistinctBy) { out << ",\"irisDistinctBy\":"; range(out, *s.irisDistinctBy); }
  if (s.irisNoLock) { out << ",\"irisNoLock\":"; range(out, *s.irisNoLock); }
  questDbQueryJson(out, s.questDbLatest, s.questDbSample);
  tdengineWindowJson(out, s.tdengineWindow);
  manticoreOptionsJson(out, s.manticoreOptions,
                        [&](const auto &name) { out << json(c.ast.identifier(name.identifier)); });
  iotDbTreeJson(out, s.iotDbRead, s.iotDbAlignedWrite, s.iotDbCommand,
                [&](const auto &path) { names(out, c, path); });
  rowLocksJson(out, s.rowLocks, [&](const auto &target) { names(out, c, target); });
  db2ReadJson(out, s.db2Read);
  db2BusinessPortionJson(out, s.db2BusinessPortion);
  derbyCursorJson(out, s.derbyCursor, [&](const auto &columns) { names(out, c, columns); });
  sapAseIsolationJson(out, s.sapAseIsolation);
  db2IsolationJson(out, "db2SetIsolation", s.db2SetIsolation);
  db2LockTimeoutJson(out, s.db2SetLockTimeout);
  firebirdSessionJson(out, s.firebirdSession);
  db2IsolationJson(out, "db2WriteIsolation", s.db2WriteIsolation);
  sqlServerOutputJson(out, s.sqlServerOutput);
  hierarchyJson(out, s.hierarchy);
  exasolSkylineJson(out, s.exasolSkyline);
  teradataSampleJson(out, s.teradataSample);
  out << ",\"groupBy\":";
  numbers(out, s.groupBy);
  out<<",\"groupingSets\":[";for(std::size_t i=0;i<s.groupingSets.size();++i){if(i)out<<',';numbers(out,s.groupingSets[i]);}out<<']';
  out << ",\"having\":" << s.having << ",\"orderBy\":";
  order(out, s.orderBy);
  sparkPartitioning(out, s.sparkPartitioning);
  if (s.googleSqlValueTable) {
    googleSqlValueTableBegin(out, *s.googleSqlValueTable);
    out << '}';
  }
  interpolationJson(out, s.clickHouseInterpolation);
  out << ",\"limit\":{\"syntax\":" << int(s.limit.syntax)
      << ",\"count\":" << s.limit.count << ",\"offset\":" << s.limit.offset
      << ",\"withTies\":" << (s.limit.withTies ? "true" : "false")
      << ",\"unit\":" << json(s.limit.unit == RowLimitUnit::Percent ? "percent" : "rows");
  if (s.limit.rowNumberRange)
    out << ",\"rowNumberRange\":{\"first\":" << s.limit.rowNumberRange->first
        << ",\"last\":" << s.limit.rowNumberRange->last << '}';
  out << "},\"namedWindows\":[";
  bool windowComma = false;
  for (const auto &w : s.namedWindows) {
    if (windowComma)
      out << ',';
    windowComma = true;
    out << "{\"name\":";
    names(out, c, QualifiedName{w.name});
    out << ",\"keys\":";
    numbers(out, w.keys);
    windowJson(out, w.specification);windowSourceJson(out,w.source);
    out << '}';
  }
  out << "]";
  if (!s.distinctOn.empty()) {
    out << ",\"distinctOn\":";
    numbers(out, s.distinctOn);
  }
  setJson(out, s.setOperation);
  if (s.mySqlQueryGroup) {
    out << ",\"mySqlQueryGroup\":" << s.tables.front().query;
    if (s.mySqlQueryGroup->trailingRowLocks)
      out << ",\"mySqlGroupedTrailingRowLocks\":" << s.mySqlQueryGroup->trailingRowLocks;
  }
  out << '}';
}
} // namespace
std::string dumpAST(const Compilation &c) {
  std::ostringstream out;
  header(out, c);
  out << ",\"expressions\":[";
  for (ExprId id = 1; id <= c.ast.size(); ++id) {
    if (id > 1)
      out << ',';
    const auto &e = c.ast.expression(id);
    out << "{\"id\":" << id << ",\"kind\":" << json(kind(e.kind))
        << ",\"range\":";
    range(out, e.range);
    out << ",\"value\":" << json(e.value) << ",\"name\":";
    names(out, c, e.name);
    if (e.exasolLocalAlias) {
      out << ",\"exasolLocalAlias\":";
      range(out, *e.exasolLocalAlias);
    }
    if (e.oracleSequenceDatabaseLink) {
      out << ",\"databaseLink\":";
      names(out, c, *e.oracleSequenceDatabaseLink);
    }
    if (!e.mySqlLiteralIntroducer.empty()) out << ",\"mySqlLiteralIntroducer\":" << json(e.mySqlLiteralIntroducer);
    firebirdLiteralCharsetJson(out, e.firebirdLiteralCharset);
    if (e.openGaussIncomingValue) out << ",\"openGaussIncomingValue\":true";
    if (e.h2IncomingValue) out << ",\"h2IncomingValue\":true";
    out << ",\"operands\":";
    numbers(out, e.operands);
    if(e.castType){out<<(e.kind==ExprKind::TypedLiteral ? ",\"literalType\":" : e.kind == ExprKind::ArrayConstructor ? ",\"arrayType\":" : (e.mySqlJsonValue || e.postgresJson) ? ",\"returnType\":" : ",\"castType\":");dumpTypeSpec(out,c,*e.castType);}
    windowJson(out, e.window);windowNullTreatmentJson(out,e.windowNullTreatment);windowValuePositionJson(out,e.windowValuePosition);windowSourceJson(out,e.windowSource);intervalJson(out,e.interval);withinGroupJson(out,e.withinGroup);constructorJson(out,e.jsonConstructor);
    informixLocationJson(out, e.informixLocation, [&](const auto &n) { names(out, c, {n}); });
    oracleIteratorJson(out, c, e);
    oracleListAggJson(out, e.oracleListAgg);
    groupConcatJson(out, e.mysqlGroupConcat);
    aggregateInputOrderJson(out, e.aggregateInputOrder);
    sqlServerFullTextJson(out, e.sqlServerFullText.get());
    mySqlFullTextJson(out, e.mySqlFullText);
    postgresJsonPredicateJson(out, e.postgresJsonPredicate);
    postgresJsonCall(out, e.postgresJson, [&](const NamePart &name) { return c.ast.identifier(name.identifier); });
    duckDbColumnsJson(out, e.duckDbColumns);
    duckDbLambdaJson(out, e.duckDbLambda, e.duckDbLambdaSymbol,
                     [&](const NamePart &name) { return c.ast.identifier(name.identifier); });
    mySqlJsonValueJson(out, e.mySqlJsonValue);
    out << ",\"query\":" << e.query
        << ",\"distinct\":" << (e.distinct ? "true" : "false")
        << ",\"explicitElse\":" << (e.explicitElse ? "true" : "false") << '}';
  }
  out << "],\"statements\":[";
  bool comma = false;
  for (const auto &s : c.statements) {
    if (comma)
      out << ',';
    comma = true;
    syntaxQuery(out, c, s);
  }
  out << "],\"nestedQueries\":[";
  for (QueryId id = 1; id <= c.ast.queryCount(); ++id) {
    if (id > 1)
      out << ',';
    out << "{\"id\":" << id << ",\"select\":";
    syntaxQuery(out, c, c.ast.query(id));
    out << '}';
  }
  out << "]}";
  return out.str();
}
std::string dumpModel(const Compilation &c, std::size_t maxBytes) {
  BoundedOutputBuffer buffer(maxBytes, c.options.shouldStop,
                             "AST JSON size limit exceeded");
  std::ostream out(&buffer);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  header(out, c);
  out << ",\"roots\":";
  numbers(out, c.model.roots);
  out << ",\"irVersion\":" << ModelProgram::formatVersion
      << ",\"sourceDialect\":" << json(dialectName(c.model.sourceDialect));
  out<<",\"types\":[";
  bool typeComma=false;
  for(const auto &type:c.model.types.all()) {
    if(typeComma)out<<',';typeComma=true;sqlTypeJson(out,type);
  }
  out<<']';
  out << ",\"queries\":[";
  bool comma = false;
  for (const auto &m : c.model) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"id\":" << m.id << ",\"kind\":" << json(statementKindName(m.kind))
        << ",\"origin\":";
    range(out, m.origin);
    modelDml(out, c, m);
    tiDbRecoveryJson(out, m.tiDbRecovery, [&](const auto &n) { strings(out, n); },
                    [&](const auto &n) { out << json(n); });
    currentOfJson(out, m.currentOf, [&](const auto &n) { out << json(n); });
    pinotOptionsJson(out, "pinotOptions", m.pinotOptions);
    pinotOptionsJson(out, "pinotEffectiveOptions", m.pinotEffectiveOptions);
    if (m.pinotMultiStage) out << ",\"pinotMultiStage\":" << (*m.pinotMultiStage ? "true" : "false");
    netezzaMaintenanceJson(out, m.netezzaMaintenance, [&](const auto &n) { strings(out, n); },
                           [&](const auto &n) { strings(out, n); });
    ksqlQueryJson(out, m.ksqlQuery);
    sqlAnywhereJson(out, c, m, [&](const auto &name) { strings(out, name); },
                    [&](const auto &column) { out << json(column); });
    cubridIndexHintsJson(out, m.cubridIndexHints, [&](const auto &name) { strings(out, name); });
    if (m.cubridOrderFilter) out << ",\"cubridOrderFilter\":" << m.cubridOrderFilter;
    druidIngestionJson(out, m.druidIngestion);
    multiInsertJson(out, m.oracleMultiInsert, m.source,
        [&](const auto &n) { strings(out, n); }, [&](const auto &columns) { strings(out, columns); });
    h2ExplainJson(out, m.h2Explain, m.source);
    h2ModeJson(out, m.h2ActiveMode, m.h2SetMode, c.model.sourceExtension);
    mysqlNdbDiskJson(out, m.mysqlNdbDisk, [&](const std::string &name) { out << json(name); });
    db2ExplainJson(out, m.db2Explain, m.source);
    mySqlExplainJson(out, m.mysqlExplain, m.source);
    tiDbExplainJson(out, m.tiDbExplain, m.source);
    oceanBaseExplainJson(out, m.oceanBaseExplain, m.source, [&](const auto &name) { strings(out, name); });
    trinoExplainJson(out, m.trinoExplain, m.source);
    damengExplainJson(out, m.damengExplain, m.source, [&](const auto &name) { out << json(name); });
    if (m.damengReadOnly) {
      out << ",\"damengReadOnly\":";
      range(out, *m.damengReadOnly);
    }
    cockroachExplainJson(out, m.cockroachExplain, m.source);
    tiDbAdvisorJson(out, m.tiDbIndexAdvisor);
    if (m.h2TableCall) out << ",\"h2TableCall\":true";
    explainJson(out, m.postgresExplain, m.source);
    postgresCursorJson(out, m.postgresCursor, m.source, [&](const auto &n) { out << json(n); });
    if (m.sqlServerCursor)
      sqlServerCursorJson(out, static_cast<const BasicSqlServerCursor<std::string,
                              std::vector<std::string>>&>(*m.sqlServerCursor),
                          m.source, [&](const auto &n) { out << json(n); },
                          [&](const auto &q) { strings(out, q); });
    sqlServerScalarsJson(out, c, m, [](const auto &item) -> const auto & { return item.binding.variable; });
    inspectionJson(out, m.inspection, [&](const auto &n) { out << json(n); },
                    [&](const auto &target) { strings(out, target); });
    couchbaseProjectionJson(out, m.couchbaseProjection);
    couchbaseBindingsJson(out, m.couchbaseBindings, [&](const auto &name) { out << json(name); });
    transactionJson(out, m.transaction, [&](const auto &n) { out << json(n); },
        [&](const auto &name) { strings(out, name); });
    oracleSessionJson(out, m.oracleSession);
    db2SchemaJson(out, m.db2Schema);
    db2zStorageJson(out, m.db2zStorage);
    if (m.mariaDbDual) {
      out << ",\"mariaDbDual\":";
      range(out, *m.mariaDbDual);
    }
    if (m.db2iLabel)
      db2iLabelJson(out, *m.db2iLabel, [&](const auto &q) { strings(out, q); },
                   [&](const auto &name) { out << json(name); });
    trinoSessionJson(out, m.trinoSession, [&](const auto &q) { strings(out, q); });
    if (m.athenaUnload)
      athenaUnloadJson(out, *m.athenaUnload, [&](const std::string &name) { out << json(name); });
    damengIdentityInsertJson(out, m.damengIdentityInsert, [&](const auto &q) { strings(out, q); });
    postgresSearchPathJson(out, m.postgresSearchPath.get());
    informixDatabaseSessionJson(out, m.informixDatabaseSession);
    if (m.useSchema) out << ",\"useSchema\":" << json(*m.useSchema);
    if (m.vitessTarget) vitessTargetJson(out, *m.vitessTarget);
    if (m.vitessVSchema)
      vitessVSchemaJson(out, *m.vitessVSchema, [&](const auto &name) { out << json(name); },
                      [&](const auto &q) { strings(out, q); });
    if (m.context.vitessTarget) vitessTargetJson(out, *m.context.vitessTarget, "vitessSessionTarget");
    if (m.vitessShow) vitessShowJson(out, *m.vitessShow, [&](const auto &q) { strings(out, q); });
    if (m.vitessExplain) vitessExplainJson(out, *m.vitessExplain, m.source);
    if (m.vitessSequence) vitessSequenceJson(out, *m.vitessSequence);
    if (m.vitessRows) out << ",\"vitessRows\":" << m.vitessRows;
    postgresRuntimeSettingJson(out, m.postgresRuntimeSetting.get());
    postgresRoleJson(out, m.postgresRole, [&](const auto &name) { out << json(name); });
    postgresEventTriggerJson(out, m.postgresEventTrigger, [&](const auto &n) { out << json(n); },
                              [&](const auto &n) { strings(out, n); });
    postgresForeignDataJson(out, m.postgresForeignData, [&](const auto &n) { out << json(n); },
                            [&](const auto &n) { strings(out, n); });
    oracleSynonymJson(out, m.oracleSynonym, [&](const auto &q) { strings(out, q); });
    oracleDatabaseLinkJson(out, m.oracleDatabaseLink, [&](const auto &n) { out << json(n); },
                           [&](const auto &n) { strings(out, n); });
    oracleStorageJson(out, m.oracleStorage, [&](const auto &n) { out << json(n); });
    postgresNotificationJson(out, m.postgresNotification, [&](const auto &part) { out << json(part); });
    postgresReindexJson(out, m.postgresReindex, [&](const auto &n) { strings(out, n); });
    spannerStreamJson(out, m.spannerChangeStream, [&](const auto &n) { strings(out, n); });
    postgresPublicationJson(out, m.postgresPublication, [&](const auto &n) { strings(out, n); },
        [&](const ModelPgPublicationPredicate &filter) {
          out << ",\"filterScope\":" << filter.scope << ",\"filterExpression\":" << filter.expression;
        });
    postgresSubscriptionJson(out, m.postgresSubscription, [&](const auto &n) { strings(out, n); });
    postgresRepackJson(out, m.postgresRepack, [&](const auto &n) { strings(out, n); });
    postgresWalWaitJson(out, m.postgresWalWait);
    postgresExtensionJson(out, c, m.postgresExtension, [&](const auto &n) { strings(out, n); });
    postgresPrivilegeJson(out, c, m.postgresPrivilege, [&](const auto &n) { strings(out, n); });
    mySqlPrivilegeJson(out, m.mySqlPrivilege, [&](const auto &n) { strings(out, n); });
    mySqlAccountManagementJson(out, m.mySqlAccount);
    mySqlReplicationJson(out, m.mySqlReplication);
    sqlServerPermissionJson(out, m.sqlServerPermission, [&](const auto &n) { strings(out, n); });
    sqlServerSetJson(out, m.sqlServerSet);
    oraclePrivilegeJson(out, m.oraclePrivilege, [&](const auto &n) { strings(out, n); });
    mysqlSignalJson(out, m.mysqlSignal, m.arguments);
    mysqlSetVariablesJson(out, m.mysqlSetTargets, m.arguments);
    mySqlLoadDataJson(out, m.mysqlLoadData);
    mySqlFileOutputJson(out, m.mysqlFileOutput);
    mySqlSelectIntoJson(out, m.mysqlSelectInto);
    db2PathJson(out, m.db2SetPath);
    oracleRoutineAlterJson(out, m.oracleRoutineAlter, [&](const auto &n) { strings(out, n); });
    preparedJson(out, c, m.prepared, m.source, [&](const auto &n) { out << json(n); });
    roleJson(out, m.role);
    pragmaJson(out, m.pragma, [&](const auto &n) { strings(out, n); });
    sqliteMaintenanceJson(out, m.sqliteMaintenance, [&](const auto &n) { strings(out, n); });
    sqlServerStatisticsJson(out, m.sqlServerUpdateStatistics, [&](const auto &n) { strings(out, n); });
    sqlServerStatisticsDdlJson(out, m.sqlServerCreateStatistics, m.sqlServerDropStatistics,
        [&](const auto &n) { strings(out, n); },
        [&](const std::string &n) { out << json(n); });
    postgresStatisticsJson(out, m.postgresStatistics, [&](const auto &n) { strings(out, n); },
                           [&](const auto &part) { out << (part ? json(*part) : "null"); });
    rowPolicyJson(out, m.rowPolicy, m.where, [&](const auto &n) { out << json(n); });
    tableLockJson(out, m.tableLock, [&](const auto &n) { strings(out, n); },
                  [&](const auto &n) { out << json(n); });
    mysqlHandlerJson(out, m.mysqlHandler, [&](const auto &n) { out << json(n); },
                     [&](const auto &n) { strings(out, n); });
    vacuumJson(out, m.vacuum, [&](const auto &n) { strings(out, n); });
    triggerJson(out, m.trigger, [&](const auto &n) { strings(out, n); });
    packageJson(out,c,m.package,[&](const auto &n){strings(out,n);});
    copyJson(out, m.copy, [&](const auto &n) { strings(out, n); });
    fabricCopyJson(out, m.fabricCopy, [&](const std::string &name) { out << json(name); });
    sqlServerBulkInsertJson(out, m.sqlServerBulkInsert, [&](const std::string &name) { out << json(name); });
    if (m.prepared && m.prepared->parameterCount)
      out << ",\"preparedParameterCount\":" << *m.prepared->parameterCount;
    setJson(out, m.setOperation);
    if (m.mySqlQueryGroup) {
      out << ",\"mySqlQueryGroup\":" << m.tables.front().query;
      if (m.mySqlQueryGroup->trailingRowLocks)
        out << ",\"mySqlGroupedTrailingRowLocks\":" << m.mySqlQueryGroup->trailingRowLocks;
    }
    out << ",\"sourceFile\":" << json(m.sourceFile) << ",\"transactionEffect\":"
        << json(transactionEffectName(m.transactionEffect)) << ",\"ddl\":";
    if (m.ddl)
      dumpDdl(out, c, *m.ddl);
    else
      out << "null";
    out << ",\"context\":{\"database\":" << json(m.context.database)
        << ",\"schema\":" << json(m.context.schema)
        << ",\"semanticEnvironment\":"
        << json(m.context.environment == SemanticEnvironment::Sql ? "sql"
                : m.context.environment ==
                        SemanticEnvironment::ProceduralCondition
                    ? "proceduralCondition"
                    : "proceduralScalar");
    if (m.context.db2iLibraryLookup) out << ",\"db2iLibraryLookup\":true";
    if (m.context.edbAutonomous) out << ",\"edbAutonomous\":true";
    if (m.context.derbySchemaUnknown) out << ",\"derbySchemaUnknown\":true";
    out << "},\"catalogChecked\":" << (m.catalogChecked ? "true" : "false")
        << ",\"distinct\":" << (m.distinct ? "true" : "false")
        << ",\"fixedJoinOrder\":" << (m.fixedJoinOrder ? "true" : "false")
        << ",\"expressions\":[";
    for (ExprId id = 1; id < m.expressions.size(); ++id) {
      if (id > 1)
        out << ',';
      const auto &e = m.expressions[id];
      out << "{\"id\":" << id << ",\"kind\":" << json(kind(e.kind))
          << ",\"value\":" << json(e.value) << ",\"name\":";
      strings(out, e.name);
      out << ",\"nameQuoted\":[";
      bool quoteComma = false;
      for (bool quoted : e.nameQuoted) {
        if (quoteComma)
          out << ',';
        quoteComma = true;
        out << (quoted ? "true" : "false");
      }
      out << "],\"unicodeString\":" << (e.unicodeString ? "true" : "false");
      if (e.oracleSequenceDatabaseLink) {
        out << ",\"databaseLink\":";
        strings(out, *e.oracleSequenceDatabaseLink);
      }
      if (!e.mySqlLiteralIntroducer.empty()) out << ",\"mySqlLiteralIntroducer\":" << json(e.mySqlLiteralIntroducer);
      firebirdLiteralCharsetJson(out, e.firebirdLiteralCharset);
      if (e.openGaussIncomingValue) out << ",\"openGaussIncomingValue\":true";
      if (e.h2IncomingValue) out << ",\"h2IncomingValue\":true";
      if (e.unresolvedBooleanName) out << ",\"unresolvedBooleanName\":true";
      out << ",\"localSymbol\":" << e.localSymbol;
      if (e.sqlServerScalar) out << ",\"sqlServerScalar\":" << *e.sqlServerScalar;
      if (e.oracleRecordConstructor) out << ",\"oracleRecordConstructor\":" << e.oracleRecordConstructor;
      if (e.oracleAssociativeConstructor)
        out << ",\"oracleAssociativeConstructor\":" << e.oracleAssociativeConstructor;
      if (e.oracleCollectionSubscript) out << ",\"oracleCollectionSubscript\":true";
      if (e.oracleCollectionMethod)
        if (const auto *method = oracleCollectionMethodSpec(*e.oracleCollectionMethod))
          out << ",\"oracleCollectionMethod\":" << json(method->name);
      if (e.oracleRecordOthers) out << ",\"oracleRecordOthers\":true";
      if (e.localRecordMember)
        out << ",\"localRecordField\":" << json(e.name.back());
      if (e.localRecordMembers > 1)
        out << ",\"localRecordMembers\":" << static_cast<unsigned>(e.localRecordMembers);
      if (e.exasolLocalAlias) {
        out << ",\"exasolLocalAlias\":";
        range(out, *e.exasolLocalAlias);
      }
      if (e.outputColumn)
        out << ",\"outputColumn\":" << *e.outputColumn;
      if (e.expandedOutputField)
        out << ",\"expandedOutputField\":" << e.expandedOutputField;
      if (e.trinoRowColumnParts)
        out << ",\"trinoRowColumnParts\":" << unsigned(e.trinoRowColumnParts);
      if (e.redshiftSuperColumnParts)
        out << ",\"redshiftSuperColumnParts\":" << unsigned(e.redshiftSuperColumnParts);
      if (e.couchbaseName) {
        const auto &binding = *e.couchbaseName;
        if (binding.kind == CouchbaseNameBinding::Kind::Document)
          out << ",\"couchbaseFieldBinding\":{\"table\":";
        else
          out << ",\"couchbaseVariableBinding\":{\"declaration\":";
        out << binding.index << ",\"scope\":" << binding.scope
            << ",\"firstField\":" << binding.firstField << '}';
      }
      out << ",\"operands\":";
      numbers(out, e.operands);
      if(e.castType){out<<(e.kind==ExprKind::TypedLiteral ? ",\"literalType\":" : e.kind == ExprKind::ArrayConstructor ? ",\"arrayType\":" : (e.mySqlJsonValue || e.postgresJson) ? ",\"returnType\":" : ",\"castType\":");dumpTypeSpec(out,c,*e.castType);}
      windowJson(out, e.window);windowNullTreatmentJson(out,e.windowNullTreatment);windowValuePositionJson(out,e.windowValuePosition);windowSourceJson(out,e.windowSource);intervalJson(out,e.interval);withinGroupJson(out,e.withinGroup);constructorJson(out,e.jsonConstructor);
      informixLocationJson(out, e.informixLocation, [&](const auto &n) { out << json(n); });
      oracleIteratorJson(out, c, e);
    oracleListAggJson(out, e.oracleListAgg);
      groupConcatJson(out, e.mysqlGroupConcat);
      aggregateInputOrderJson(out, e.aggregateInputOrder);
      sqlServerFullTextJson(out, e.sqlServerFullText.get());
      mySqlFullTextJson(out, e.mySqlFullText);
      postgresJsonPredicateJson(out, e.postgresJsonPredicate);
      postgresJsonCall(out, e.postgresJson, [](const std::string &name) { return name; });
      duckDbColumnsJson(out, e.duckDbColumns);
      duckDbLambdaJson(out, e.duckDbLambda, e.duckDbLambdaSymbol, [](const auto &name) { return name; });
      mySqlJsonValueJson(out, e.mySqlJsonValue);
      if(e.kind==ExprKind::Case) out << ",\"implicitCaseElse\":" << (e.implicitCaseElse?"true":"false");
      if(e.kind==ExprKind::Call) out<<",\"routineKind\":"<<json(routineKindName(callKind(e,c.dialect)))
          <<",\"volatility\":"<<json(volatilityName(callVolatility(e,c.dialect)))
          <<",\"routineResolved\":"<<(e.routineResolved?"true":"false")
          <<",\"routineSchema\":"<<json(e.routineSchema);
      if (e.oracleMacroExpansion)
        out << ",\"oracleMacroExpansion\":"
            << json(*e.oracleMacroExpansion == OracleSqlMacroKind::Table ? "table" : "scalar");
      if (e.oracleMacroOperand) {
        out << ",\"oracleMacroOperand\":"
            << json(e.oracleMacroOperand->kind == OracleMacroOperandKind::Relation ? "relation" : "columnNames");
      }
      out << ",\"type\":" << int(e.type) << ",\"sqlType\":" << e.sqlType << ",\"origin\":";
      range(out, e.origin);
      out << ",\"query\":" << e.query
          << ",\"distinct\":" << (e.distinct ? "true" : "false");
      if (!e.coalescedBindings.empty()) {
        out << ",\"coalescedBindings\":[";
        bool first = true;
        for (const auto &b : e.coalescedBindings) {
          if (!first)
            out << ',';
          first = false;
          out << "{\"scope\":" << b.scope << ",\"table\":" << b.table
              << ",\"column\":" << b.column << '}';
        }
        out << ']';
      }
      if (e.binding)
        out << ",\"binding\":{\"table\":" << e.binding->table
            << ",\"column\":" << e.binding->column
            << ",\"scope\":" << e.binding->scope << '}';
      if (e.rowBinding)
        out << ",\"rowBinding\":{\"table\":" << e.rowBinding->table << ",\"scope\":" << e.rowBinding->scope << '}';
      out << '}';
    }
    out << "],\"tableQuery\":" << int(m.tableQuery)
        << ",\"valuesQuery\":" << (m.valuesQuery ? "true" : "false")
        << ",\"sqlServerValueConstructor\":" << (m.sqlServerValueConstructor ? "true" : "false")
        << ",\"recursiveWith\":" << (m.recursiveWith ? "true" : "false") << ",\"ctes\":[";
    bool pc = false;
    for (const auto &cte : m.ctes) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":" << json(cte.name) << ",\"columns\":";
      strings(out, cte.columns);
      out << ",\"query\":" << cte.query
          << ",\"materialization\":" << int(cte.materialization);
      cteTraversalJson(out, cte, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &keys) { strings(out, keys); });
      if (cte.definition) {
        out << ",\"arityKnown\":" << (cte.definition->arityKnown ? "true" : "false")
            << ",\"outputColumns\":[";
        for (std::size_t i = 0; i < cte.definition->columns.size(); ++i) {
          if (i) out << ',';
          out << json(cte.definition->columns[i].name);
        }
        out << ']';
      }
      out << '}';
    }
    out << "],\"projections\":[";
    pc = false;
    for (const auto &p : m.projections) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"expression\":" << p.expression
          << ",\"alias\":" << json(p.alias) << ",\"implicitAlias\":" << (p.implicitAlias?"true":"false");
      if (!p.trinoWildcardAliases.empty()) {
        out << ",\"trinoWildcardAliases\":";
        strings(out, p.trinoWildcardAliases);
      }
      if (p.compositeFields) {
        out << ",\"compositeWidthKnown\":" << (p.compositeFields->arityKnown ? "true" : "false")
            << ",\"expandedFields\":[";
        bool first = true;
        for (const auto &field : p.compositeFields->columns) {
          if (!first) out << ',';
          first = false;
          out << json(field.name);
        }
        out << ']';
      }
      if (p.sqlServerAssignment) sqlServerAssignmentJson(out, *p.sqlServerAssignment, p.expression);
      if (!p.excludedColumns.empty()) {
        out << ",\"excludedColumns\":[";
        for (std::size_t i = 0; i < p.excludedColumns.size(); ++i) {
          if (i) out << ',';
          const auto &name = p.excludedColumns[i].name;
          if (name.size() == 1) out << json(name.front());
          else strings(out, name);
        }
        out << ']';
      }
      if (!p.replacements.empty()) {
        out << ",\"replacements\":[";
        bool first = true;
        for (const auto &replacement : p.replacements) {
          if (!first) out << ',';
          first = false;
          out << "{\"expression\":" << replacement.expression << ",\"target\":" << json(replacement.target)
              << ",\"targetRange\":";
          range(out, replacement.targetOrigin);
          out << '}';
        }
        out << ']';
      }
      if (!p.renames.empty()) {
        out << ",\"renames\":[";
        bool first = true;
        for (const auto &rename : p.renames) {
          if (!first) out << ',';
          first = false;
          out << "{\"source\":";
          strings(out, rename.source);
          out << ",\"target\":" << json(rename.target) << ",\"range\":";
          range(out, rename.origin);
          out << '}';
        }
        out << ']';
      }
      out << '}';
    }
    out << "],\"tables\":[";
    pc = false;
    for (const auto &t : m.tables) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":";
      strings(out, t.name);
      couchbaseSourceJson(out, t.couchbaseSource, [&](const auto &name) { out << json(name); });
      drillFileReadJson(out, c, t.drillFileRead);
      if (t.xuguSubpartition) out << ",\"xuguSubpartition\":true";
      if (!t.iotDbWildcards.empty()) {
        out << ",\"iotDbWildcards\":";
        numbers(out, t.iotDbWildcards);
      }
      out << ",\"columnAliases\":";
      strings(out, t.columnAliases);
      out << ",\"alias\":" << json(t.alias) << ",\"join\":" << int(t.join)
          << ",\"on\":" << t.condition << ",\"query\":" << t.query
          << ",\"workingTableOf\":" << t.workingTableOf
          << ",\"inheritance\":" << int(t.inheritance)
          << ",\"pseudo\":" << (t.pseudo ? "true" : "false");
      oracleDatabaseLinkReferenceJson(out, t.oracleDatabaseLink);
      informixLocationJson(out, t.informixLocation, [&](const auto &n) { out << json(n); });
      if (t.mysqlDual) out << ",\"mysqlDual\":true";
      if (t.sqlServerTableVariable) out << ",\"tableVariable\":true";
      if (t.oracleSynonym != OracleSynonymResolution::None)
        out << ",\"oracleSynonymResolution\":" << int(t.oracleSynonym);
      if (t.rowVersion) out << ",\"rowVersion\":" << json(*t.rowVersion == DmlRowVersion::Old ? "old" : "new");
      samplingJson(out,t.sampling);
      if (!t.partitionSelection.empty()) {
        out << ",\"partitionSelection\":";
        strings(out, t.partitionSelection);
      }
      indexHintsJson(out, t.indexHints, [&](const auto &entries) { strings(out, entries); });
      sqlServerHintsJson(out, t.sqlServerHints, [&](const auto &entry) { out << json(entry); },
                         [&](const auto &entries) { strings(out, entries); });
      clickHouseSamplingJson(out, t.clickHouseSampling);
      if (t.finalRead) out << ",\"finalRead\":true";
      rowMatchJson(out,t.rowMatch,[&](const auto &field) { out << json(field); });
      if (t.postgresFunction==PostgresRowFunction::Unnest) out << ",\"unnestFunction\":true";
      if (t.postgresFunction==PostgresRowFunction::GenerateSeries) out << ",\"postgresFunction\":\"generate_series\"";
      if (t.ordinalityColumn)
        out << (t.postgresFunction==PostgresRowFunction::Unnest?",\"unnestOrdinality\":":",\"ordinalityColumn\":")
            << json(*t.ordinalityColumn);
      jsonTableJson(out, c, t.jsonTable, [&](const auto &n) { out << json(n); });
      postgresJsonTableJson(out, c, t.postgresJsonTable, [](const std::string &n) { return n; });
      h2RowFunctionJson(out, c, t.h2RowFunction, [](const std::string &name) { return name; });
      if (t.snowflakeFlatten) snowflakeFlattenJson(out, t.snowflakeFlatten->syntax);
      sqliteJsonWalkJson(out, t.sqliteJsonWalk);
      questDbTimestampOverrideJson(out, t.questDbTimestampOverride, [](const auto &column) -> const auto & { return column; });
      spannerChangeReadJson(out, t.spannerChangeRead);
      if (t.oracleRowSource) oracleRowSourceJson(out, t.oracleRowSource->syntax);
      if (t.trinoUnnest) trinoUnnestJson(out, t.trinoUnnest->syntax);
      if (t.googleSqlUnnest)
        googleSqlUnnestJson(out, t.googleSqlUnnest->syntax, [&](const auto &name) { out << json(name); });
      if (t.redshiftSuperSource)
        redshiftSuperSourceJson(out, t.redshiftSuperSource->syntax, [&](const auto &name) { out << json(name); },
                                &t.redshiftSuperSource->argumentTables);
      if (t.sparkGenerator)
        sparkGeneratorJson(out, t.sparkGenerator->syntax, [&](const auto &name) { strings(out, name); });
      if (t.firebirdProcedure) firebirdProcedureSourceJson(out, *t.firebirdProcedure);
      if (t.derbyTableFunction) out << ",\"derbyTableFunction\":" << t.derbyTableFunction;
      oracleFlashbackJson(out, t.oracleFlashback);
      netezzaTimeTravelJson(out, t.netezzaTimeTravel);
      snowflakeTimeTravelJson(out, t.snowflakeTimeTravel);
      hsqlDbHistoryJson(out, t.hsqlDbHistory);
      ydbIndexViewJson(out, t.ydbIndexView, [](const auto &name) -> const auto & { return name; });
      tiDbSnapshotJson(out, t.tiDbSnapshot);
      doltRevisionJson(out, t.doltRevision);
      postgresTableFunctionJson(out, c, t.postgresTableFunction, [&](const auto &n) { out << json(n); });
      sqlServerTableFunctionJson(out, c, t.sqlServerFunction, [&](const auto &n) { out << json(n); });
      pivotJson(out, t.pivot, [&](const auto &n) { out << json(n); },
                [&](const auto &n) { strings(out, n); });
      unpivotJson(out,t.unpivot,[&](const auto &n) { out << json(n); });
      out << '}';
    }
    out << "],\"scope\":{\"parent\":";
    if (m.scope.parent)
      out << *m.scope.parent;
    else
      out << "null";
    if (m.scope.parentTables) {
      out << ",\"parentTables\":";
      numbers(out, *m.scope.parentTables);
    }
    out << ",\"tables\":[";
    pc = false;
    for (const auto &symbol : m.scope.tables) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":" << json(symbol.name) << ",\"table\":" << symbol.table
          << '}';
    }
    out << "]},\"prewhere\":" << m.prewhere << ",\"where\":" << m.where
        << ",\"qualify\":" << m.qualify;
    if (m.systemTime) out << ",\"systemTime\":" << m.systemTime;
    fabricWarehouseSnapshotJson(out, m.fabricWarehouseSnapshot);
    if (m.fabricWarehouseFromFirst) out << ",\"fromFirst\":true";
    if (m.fabricWarehouseOrderAll)
      out << ",\"orderByAll\":\"" << (m.fabricWarehouseOrderAll->descending == true ? "DESC" : "ASC") << '"';
    if (m.groupByAll) out << ",\"groupByAll\":true";
    if (m.oracleGroupingKeysResolved) out << ",\"oracleGroupingKeysResolved\":true";
    if (m.context.oracleGroupByPositionEnabled) out << ",\"oracleGroupByPositionEnabled\":true";
    if (const auto &super = m.context.redshiftSuperSettings) {
      out << ",\"redshiftSuperSettings\":{\"caseSensitiveAttributes\":" << (super->caseSensitiveAttributes ? "true" : "false")
          << ",\"caseSensitiveIdentifiers\":" << (super->caseSensitiveIdentifiers ? "true" : "false")
          << ",\"nullOnNavigationError\":" << (super->nullOnNavigationError ? "true" : "false")
          << ",\"nullOnCastError\":" << (super->nullOnCastError ? "true" : "false")
          << ",\"nullOnParseError\":" << (super->nullOnParseError ? "true" : "false") << '}';
    }
    if (c.options.extension == SqlExtension::IvorySql)
      out << ",\"effectiveIvorySqlMode\":" <<
          json(m.context.ivorySqlMode == IvorySqlMode::Oracle ? "oracle" : "pg");
    if (m.context.polarSkipPartitionValidation)
      out << ",\"effectivePolarSkipPartitionValidation\":" << (*m.context.polarSkipPartitionValidation ? "true" : "false");
    if (m.groupQuantifier)
      out << ",\"groupQuantifier\":" << json(m.groupQuantifier->value == GroupingQuantifier::All ? "all" : "distinct")
          << ",\"groupingSetMultiplicityResolved\":" << (m.groupingSetMultiplicityResolved ? "true" : "false");
    limitByJson(out, m.limitBy);
    if (m.verticaProjectionSegmentation) out << ",\"verticaProjectionSegmentation\":" << m.verticaProjectionSegmentation;
    cqlOptionsJson(out, m);
    if (m.accessDistinctRow) out << ",\"accessDistinctRow\":true";
    if (m.irisDistinctBy) { out << ",\"irisDistinctBy\":"; range(out, *m.irisDistinctBy); }
    if (m.irisNoLock) { out << ",\"irisNoLock\":"; range(out, *m.irisNoLock); }
    questDbQueryJson(out, m.questDbLatest, m.questDbSample);
    tdengineWindowJson(out, m.tdengineWindow);
    manticoreOptionsJson(out, m.manticoreOptions, [&](const auto &name) { out << json(name); });
    iotDbTreeJson(out, m.iotDbRead, m.iotDbAlignedWrite, m.iotDbCommand,
                  [&](const auto &path) { strings(out, path); });
    rowLocksJson(out, m.rowLocks, [&](const auto &target) { strings(out, target); });
    if (m.spannerViewReferences) {
      out << ",\"spannerViewReferences\":[";
      bool comma = false;
      for (const auto &ref : *m.spannerViewReferences) {
        if (comma) out << ',';
        comma = true;
        out << "{\"database\":" << json(ref.database) << ",\"schema\":" << json(ref.schema)
            << ",\"relation\":" << json(ref.relation) << ",\"columns\":";
        strings(out, ref.columns);
        out << ",\"projectedColumns\":";
        strings(out, ref.projectedColumns);
        out << ",\"range\":";
        range(out, ref.origin);
        out << '}';
      }
      out << ']';
    }
    db2ReadJson(out, m.db2Read);
    db2BusinessPortionJson(out, m.db2BusinessPortion);
    derbyCursorJson(out, m.derbyCursor, [&](const auto &columns) { strings(out, columns); });
    sapAseIsolationJson(out, m.sapAseIsolation);
    db2IsolationJson(out, "db2SetIsolation", m.db2SetIsolation);
    db2LockTimeoutJson(out, m.db2SetLockTimeout);
    firebirdSessionJson(out, m.firebirdSession);
    if (m.context.firebirdDecFloat.rounding)
      out << ",\"firebirdDecFloatRounding\":" << json(firebirdDecFloatRoundingName(*m.context.firebirdDecFloat.rounding));
    if (m.context.firebirdDecFloat.traps) {
      out << ",\"firebirdDecFloatTraps\":";
      firebirdTrapsJson(out, *m.context.firebirdDecFloat.traps);
    }
    if (m.context.firebirdTimeZone)
      out << ",\"firebirdTimeZone\":" << json(*m.context.firebirdTimeZone);
    db2IsolationJson(out, "db2WriteIsolation", m.db2WriteIsolation);
    if (m.context.db2SessionIsolation)
      out << ",\"db2SessionIsolation\":" << json(db2IsolationName(*m.context.db2SessionIsolation));
    if (m.context.db2LockTimeoutSeconds)
      out << ",\"db2LockTimeoutSeconds\":" << *m.context.db2LockTimeoutSeconds;
    if (m.context.sqlServerAnsiNulls)
      out << ",\"sqlServerAnsiNulls\":" << (*m.context.sqlServerAnsiNulls ? "true" : "false");
    if (m.context.db2RoutinePath) {
      out << ",\"db2RoutinePath\":";
      strings(out, *m.context.db2RoutinePath);
    }
    if (m.context.trinoRoutinePath) {
      out << ",\"trinoRoutinePath\":[";
      for (std::size_t i = 0; i < m.context.trinoRoutinePath->size(); ++i) {
        if (i) out << ',';
        strings(out, m.context.trinoRoutinePath->at(i));
      }
      out << ']';
    }
    sqlServerOutputJson(out, m.sqlServerOutput);
    hierarchyJson(out, m.hierarchy);
    exasolSkylineJson(out, m.exasolSkyline);
    teradataSampleJson(out, m.teradataSample);
    if (!m.distinctOn.empty()) {
      out << ",\"distinctOn\":";
      numbers(out, m.distinctOn);
    }
    out << ",\"groupBy\":";
    numbers(out, m.groupBy);
    out<<",\"groupingSets\":[";for(std::size_t i=0;i<m.groupingSets.size();++i){if(i)out<<',';numbers(out,m.groupingSets[i]);}out<<']';
    out << ",\"having\":" << m.having << ",\"orderBy\":";
    order(out, m.orderBy);
    sparkPartitioning(out, m.sparkPartitioning);
    if (m.googleSqlValueTable) {
      const auto &value = *m.googleSqlValueTable;
      googleSqlValueTableBegin(out, value.syntax);
      out << ",\"arityKnown\":" << (value.arityKnown ? "true" : "false")
          << ",\"rowType\":" << value.rowType << ",\"fields\":[";
      for (std::size_t i = 0; i < value.fields.size(); ++i) {
        if (i) out << ',';
        const auto &field = value.fields[i];
        out << "{\"name\":" << json(field.name) << ",\"expression\":" << field.expression << ",\"bindings\":[";
        for (std::size_t j = 0; j < field.bindings.size(); ++j) {
          if (j) out << ',';
          const auto &column = field.bindings[j];
          out << "{\"table\":" << column.table << ",\"column\":" << column.column << ",\"scope\":" << column.scope << '}';
        }
        out << "]}";
      }
      out << "]}";
    }
    interpolationJson(out, m.clickHouseInterpolation);
    out << ",\"namedWindows\":[";
    bool namedComma = false;
    for (const auto &w : m.namedWindows) {
      if (namedComma)
        out << ',';
      namedComma = true;
      out << "{\"name\":" << json(w.name) << ",\"keys\":";
      numbers(out, w.keys);
      windowJson(out, w.specification);windowSourceJson(out,w.source);
      out << '}';
    }
    out << "],\"limit\":" << m.limit << ",\"offset\":" << m.offset
        << ",\"limitWithTies\":" << (m.limitWithTies ? "true" : "false")
        << ",\"limitUnit\":" << json(m.limitUnit == RowLimitUnit::Percent ? "percent" : "rows");
    if (m.rowNumberRange)
      out << ",\"rowNumberRange\":{\"first\":" << m.rowNumberRange->first
          << ",\"last\":" << m.rowNumberRange->last << '}';
    if (m.selectInto) {
      out << ",\"selectInto\":{\"mode\":" << int(m.selectInto->mode) << ",\"targets\":";
      numbers(out, m.selectInto->targets);
      if (!m.selectInto->fields.empty()) {
        out << ",\"fields\":[";
        for (std::size_t i = 0; i < m.selectInto->fields.size(); ++i) {
          const auto &field = m.selectInto->fields[i];
          if (i) out << ',';
          out << "{\"target\":" << field.target << ",\"path\":";
          strings(out, field.path);
          out << ",\"range\":";
          range(out, field.origin);
          out << '}';
        }
        out << ']';
      }
      if (m.selectInto->recordTarget) out << ",\"recordTarget\":true";
      if (m.selectInto->mariaDbRecordFieldWidth) out << ",\"mariaDbRecordFieldWidth\":true";
      out << '}';
    }
    out << '}';
  }
  out << "]}";
  return std::move(buffer.value);
}
} // namespace quesail::sql::compiler
