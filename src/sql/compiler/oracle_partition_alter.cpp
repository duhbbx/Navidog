#include "oracle_partition.hpp"
#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
using Action = OraclePartitionOperationKind;
using Method = OraclePartitionMethod;
struct ActionKeyword {
  Action kind;
  std::string_view text;
};
constexpr ActionKeyword actions[]{
    {Action::Add, "ADD"}, {Action::Drop, "DROP"}, {Action::Truncate, "TRUNCATE"},
    {Action::Exchange, "EXCHANGE"}, {Action::Rename, "RENAME"}, {Action::Move, "MOVE"},
    {Action::Split, "SPLIT"}, {Action::Merge, "MERGE"}, {Action::Coalesce, "COALESCE"}};
} // namespace

std::string_view oraclePartitionOperationName(Action action) {
  const auto found = std::find_if(std::begin(actions), std::end(actions),
      [action](const auto &entry) { return entry.kind == action; });
  return found == std::end(actions) ? std::string_view{} : found->text;
}

bool Parser::oraclePartitionAlter(DdlSyntax &ddl) {
  const auto partitionAhead = [&](std::size_t offset) {
    return at("PARTITION", offset) || at("PARTITIONS", offset) ||
           at("SUBPARTITION", offset) || at("SUBPARTITIONS", offset);
  };
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (completionNameAhead()) {
    for (const auto &action : actions)
      nameCompletionProbe_->keywords.emplace_back(std::string(action.text) +
          (action.kind == Action::Merge ? " PARTITIONS" : " PARTITION"));
  }
  const auto found = std::find_if(std::begin(actions), std::end(actions),
      [&](const auto &item) { return at(item.text); });
  if (found == std::end(actions)) return false;
  if (!partitionAhead(1)) {
    if (nameCompletionProbe_ && tokens_[std::min(cursor_ + 1, tokens_.size() - 1)].range.begin == nameCompletionProbe_->offset) {
      if (found->kind == Action::Merge) nameCompletionProbe_->keywords = {"PARTITIONS", "SUBPARTITIONS"};
      else nameCompletionProbe_->keywords = {"PARTITION", "SUBPARTITION"};
    }
    return false;
  }

  auto operation = std::make_shared<BasicOraclePartitionOperation<NamePart, QualifiedName>>();
  operation->origin.begin = take().range.begin;
  const auto kind = operation->kind = found->kind;
  operation->subpartition = at("SUBPARTITION") || at("SUBPARTITIONS");
  operation->plural = at("PARTITIONS") || at("SUBPARTITIONS");
  const std::string_view singular = operation->subpartition ? "SUBPARTITION" : "PARTITION";
  if (kind == Action::Merge && !operation->plural)
    fail("Oracle MERGE requires PARTITIONS or SUBPARTITIONS");
  if (kind != Action::Drop && kind != Action::Truncate && kind != Action::Merge && operation->plural)
    fail("this Oracle operation requires singular PARTITION or SUBPARTITION");
  if (operation->subpartition && (kind == Action::Add || kind == Action::Coalesce))
    fail("adding or coalescing Oracle subpartitions requires MODIFY PARTITION", DiagnosticCode::UnsupportedSyntax);
  take();

  const auto target = [&] {
    syntaxNode();
    auto &entry = operation->targets.emplace_back();
    entry.origin.begin = current().range.begin;
    suggest({"FOR"});
    if (eat("FOR")) {
      expect("(");
      entry.keyValues = oraclePartitionTuple(false);
      expect(")");
    } else entry.name = namePart();
    entry.origin.end = previous().range.end;
  };
  const auto tablespace = [&]() -> std::optional<NamePart> {
    return eat("TABLESPACE") ? std::optional<NamePart>(namePart()) : std::nullopt;
  };
  const auto definition = [&](bool boundsAllowed, bool nameRequired) {
    syntaxNode();
    OraclePartitionDescriptor<NamePart> part;
    part.origin.begin = previous().range.end;
    if (nameRequired || (!at("VALUES") && !at("TABLESPACE") && !at("UPDATE") &&
        !at("PARALLEL") && !at("NOPARALLEL") && !at("ONLINE") && !at(",") &&
        !at(")") && !at(";") && current().kind != TokenKind::End))
      part.name = namePart();
    std::optional<Method> method;
    if (boundsAllowed && eat("VALUES")) {
      if (eat("LESS")) {
        expect("THAN");
        method = Method::Range;
      } else method = Method::List;
      expect("(");
      if (*method == Method::Range) {
        part.rangeUpperBound = true;
        part.bounds.push_back(oraclePartitionTuple(true));
      }
      else if (eat("DEFAULT")) part.defaultPartition = true;
      else {
        part.groupedValues = at("(");
        part.bounds = oraclePartitionListValues(part.groupedValues);
      }
      expect(")");
    }
    if (kind == Action::Add) {
      if (!operation->definitions.empty() && method != operation->addMethod)
        fail("mixed Oracle partition definitions in one ADD operation");
      operation->addMethod = method;
    }
    part.tablespace = tablespace();
    part.origin.end = previous().range.end;
    operation->definitions.push_back(std::move(part));
  };
  switch (kind) {
  case Action::Add:
    do {
      if (!operation->definitions.empty()) expect(singular);
      definition(true, false);
    } while (eat(","));
    break;
  case Action::Drop:
  case Action::Truncate:
    do { target(); } while (eat(","));
    if (kind == Action::Truncate) {
      if (eat("DROP")) {
        operation->storage = eat("ALL") ? OraclePartitionStorage::DropAll : OraclePartitionStorage::Drop;
        expect("STORAGE");
      } else if (eat("REUSE")) {
        operation->storage = OraclePartitionStorage::Reuse;
        expect("STORAGE");
      }
    }
    break;
  case Action::Exchange:
    target();
    suggest({"WITH TABLE"});
    expect("WITH");
    expect("TABLE");
    operation->exchangeTable = referencedName(NameCompletionKind::Table);
    if (operation->exchangeTable.size() > 2) fail("Oracle exchange table permits at most a schema qualifier");
    suggest({"INCLUDING INDEXES", "EXCLUDING INDEXES", "WITH VALIDATION", "WITHOUT VALIDATION", "UPDATE INDEXES"});
    if (at("INCLUDING") || at("EXCLUDING")) {
      operation->includeIndexes = eat("INCLUDING");
      if (!*operation->includeIndexes) expect("EXCLUDING");
      expect("INDEXES");
    }
    if (at("WITH") || at("WITHOUT")) {
      operation->validate = eat("WITH");
      if (!*operation->validate) expect("WITHOUT");
      expect("VALIDATION");
    }
    break;
  case Action::Rename:
    target();
    suggest({"TO"});
    expect("TO");
    operation->renamed = namePart();
    break;
  case Action::Move:
    target();
    suggest({"TABLESPACE", "UPDATE INDEXES", "ONLINE"});
    operation->tablespace = tablespace();
    break;
  case Action::Split:
    target();
    suggest({"AT", "VALUES", "INTO"});
    if (eat("AT")) {
      expect("(");
      operation->splitValues.push_back(oraclePartitionTuple(false));
      expect(")");
    } else if (eat("VALUES")) {
      operation->splitKind = OraclePartitionSplitKind::List;
      expect("(");
      operation->splitGroupedValues = at("(");
      operation->splitValues = oraclePartitionListValues(operation->splitGroupedValues);
      expect(")");
    } else operation->splitKind = OraclePartitionSplitKind::Into;
    if (operation->splitKind == OraclePartitionSplitKind::Into || at("INTO")) {
      expect("INTO");
      expect("(");
      do {
        expect(singular);
        definition(operation->splitKind == OraclePartitionSplitKind::Into, true);
      } while (eat(","));
      expect(")");
    }
    break;
  case Action::Merge:
    target();
    if (eat("TO")) {
      operation->mergeThrough = true;
      target();
    } else {
      expect(",");
      do { target(); } while (eat(","));
    }
    if (eat("INTO")) {
      expect(singular);
      definition(false, true);
    }
    break;
  case Action::Coalesce:
    break;
  }
  if (kind != Action::Rename) {
    if (eat("UPDATE")) {
      operation->indexes = eat("GLOBAL") ? OraclePartitionIndexes::Global : OraclePartitionIndexes::All;
      expect("INDEXES");
    }
    if (eat("PARALLEL")) {
      operation->parallel = 0;
      if (current().kind == TokenKind::Number) {
        const auto &token = current();
        const auto end = token.value.data() + token.value.size();
        std::uint32_t degree = 0;
        const auto parsed = std::from_chars(token.value.data(), end, degree);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !degree)
          fail("Oracle partition PARALLEL requires a positive integer degree");
        take();
        operation->parallel = degree;
      }
    }
    if (kind == Action::Move || kind == Action::Split) operation->online = eat("ONLINE");
    if (kind == Action::Truncate || kind == Action::Exchange) operation->cascade = eat("CASCADE");
  }
  operation->origin.end = previous().range.end;
  ddl.oraclePartitionOperation = std::move(operation);
  return true;
}

void validateOraclePartitionOperation(Compilation &c, const ModelStatement &statement, const CatalogSnapshot *catalog) {
  const auto &ddl = *statement.ddl;
  const auto &operation = *ddl.oraclePartitionOperation;
  const auto kind = operation.kind;
  const auto report = [&](SourceRange range, std::string description) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(description));
  };
  const auto known = catalog && catalog->current() ? catalog->findTable(statement.context, ddl.name) : std::nullopt;
  const auto method = known ? (operation.subpartition ? known->oracleSubpartitionMethod : known->oraclePartitionMethod) : std::nullopt;
  const auto arity = known ? (operation.subpartition ? known->oracleSubpartitionArity : known->oraclePartitionArity) : 0;
  if (method == Method::Unpartitioned) {
    report(operation.origin, "Oracle partition maintenance requires a partitioned target");
  } else if (method) {
    if (kind == Action::Coalesce && *method != Method::Hash)
      report(operation.origin, "Oracle COALESCE PARTITION requires hash partitioning");
    if ((kind == Action::Drop || kind == Action::Split || kind == Action::Merge) && *method == Method::Hash)
      report(operation.origin, "Oracle hash partitions cannot be dropped, split or merged");
    if (kind == Action::Split && *method == Method::System)
      report(operation.origin, "Oracle system partitions cannot be split");
    if (operation.addMethod && *operation.addMethod != *method)
      report(operation.origin, "Oracle ADD PARTITION values must match the table's partition strategy");
    if (kind == Action::Add && !operation.addMethod && (*method == Method::Range || *method == Method::List))
      report(operation.origin, "Oracle range or list partitions require VALUES");
    if (kind == Action::Add && *method == Method::Hash && operation.definitions.size() > 1)
      report(operation.origin, "Oracle permits one hash partition per ADD operation");
    if (kind == Action::Split && ((*method == Method::List && operation.splitKind == OraclePartitionSplitKind::At) ||
        (*method == Method::Range && operation.splitKind == OraclePartitionSplitKind::List)))
      report(operation.origin, "Oracle SPLIT values must match the partition strategy");
  }
  if (kind == Action::Add && known && known->oracleRangeHasUnboundedEnd)
    report(operation.origin, "Oracle cannot add a range partition above an existing all-MAXVALUE bound; split it instead");
  if (!operation.targets.empty()) {
    const bool byName = operation.targets.front().name.has_value();
    std::unordered_set<std::string_view> names;
    for (const auto &target : operation.targets) {
      checkStop(c);
      if (target.name.has_value() != byName)
        report(target.origin, "Oracle cannot mix named and FOR partition selectors in one operation");
      if (target.name && !names.insert(*target.name).second)
        report(target.origin, "duplicate Oracle partition target: " + *target.name);
      if (!target.name && arity && target.keyValues.size() != arity)
        report(target.origin, "Oracle partition selector width does not match the partition key");
    }
  }
  if (kind == Action::Split && !operation.definitions.empty()) {
    const auto size = operation.definitions.size();
    if (size < 2 || (operation.splitKind != OraclePartitionSplitKind::Into && size != 2))
      report(operation.origin, "Oracle SPLIT AT or VALUES needs two new partitions; SPLIT INTO needs at least two");
  }
  std::unordered_set<std::string_view> destinationNames;
  for (const auto &part : operation.definitions) {
    checkStop(c);
    if (part.name && !destinationNames.insert(*part.name).second)
      report(part.origin, "duplicate Oracle partition definition: " + *part.name);
    if (arity && !part.bounds.empty()) {
      if (part.rangeUpperBound || part.groupedValues) {
        for (const auto &values : part.bounds)
          if (values.size() != arity) report(part.origin, "Oracle partition bound width does not match the partition key");
      } else if (part.bounds.size() % arity)
        report(part.origin, "Oracle list partition bound count does not match the partition key");
    }
  }
  if (arity && !operation.splitValues.empty()) {
    if (operation.splitKind == OraclePartitionSplitKind::At || operation.splitGroupedValues) {
      for (const auto &values : operation.splitValues)
        if (values.size() != arity) report(operation.origin, "Oracle split boundary width does not match the partition key");
    } else if (operation.splitValues.size() % arity)
      report(operation.origin, "Oracle split list value count does not match the partition key");
  }
  const auto validateTuple = [&](const auto &values, bool range) {
    for (const auto &value : values)
      validateOraclePartitionExpression(c, statement, value.expression, range);
  };
  for (const auto &target : operation.targets) validateTuple(target.keyValues, false);
  for (const auto &part : operation.definitions)
    for (const auto &values : part.bounds) validateTuple(values, part.rangeUpperBound);
  for (const auto &values : operation.splitValues)
    validateTuple(values, operation.splitKind == OraclePartitionSplitKind::At);
}
} // namespace quesail::sql::compiler
