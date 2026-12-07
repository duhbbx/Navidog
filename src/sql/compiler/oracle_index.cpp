#include "oracle_index.hpp"
#include "parser.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Operation = OracleIndexOperation;
using Kind = OracleIndexOptionKind;
using Compression = OracleIndexCompressionMode;
using Parallelism = OracleIndexParallelism;

bool optionAvailable(Kind kind, Operation operation, bool subpartition) {
  if (operation == Operation::Drop) return kind == Kind::Online || kind == Kind::Force;
  if (operation == Operation::Unusable) return kind == Kind::Online;
  if (operation == Operation::Attributes)
    return kind == Kind::Parallel || kind == Kind::Logging || kind == Kind::Visibility ||
           kind == Kind::PctFree || kind == Kind::IniTrans;
  if (operation == Operation::Rebuild) {
    if (subpartition) return kind == Kind::Tablespace || kind == Kind::Online || kind == Kind::Parallel;
    return kind == Kind::Tablespace || kind == Kind::Reverse || kind == Kind::Parallel || kind == Kind::Compression ||
           kind == Kind::Logging || kind == Kind::Online || kind == Kind::PctFree || kind == Kind::IniTrans;
  }
  return operation == Operation::Create && kind != Kind::Force;
}

template<class Spec>
const auto *option(const Spec &index, Kind kind) {
  const auto found = std::find_if(index.options.begin(), index.options.end(),
      [&](const auto &value) { return value.kind == kind; });
  return found == index.options.end() ? nullptr : &*found;
}
} // namespace

std::string_view oracleIndexOperationName(OracleIndexOperation operation) {
  switch (operation) {
  case Operation::Create: return "CREATE";
  case Operation::Rebuild: return "REBUILD";
  case Operation::Rename: return "RENAME TO";
  case Operation::Attributes: return "ATTRIBUTES";
  case Operation::Unusable: return "UNUSABLE";
  case Operation::Coalesce: return "COALESCE";
  case Operation::Monitor: return "MONITORING USAGE";
  case Operation::Unmonitor: return "NOMONITORING USAGE";
  case Operation::Enable: return "ENABLE";
  case Operation::Disable: return "DISABLE";
  case Operation::Drop: return "DROP";
  }
  return {};
}
std::string_view oracleIndexOptionName(OracleIndexOptionKind kind) {
  switch (kind) {
  case Kind::Tablespace: return "TABLESPACE";
  case Kind::Reverse: return "REVERSE";
  case Kind::Sort: return "SORT";
  case Kind::Parallel: return "PARALLEL";
  case Kind::Compression: return "COMPRESSION";
  case Kind::Logging: return "LOGGING";
  case Kind::Visibility: return "VISIBILITY";
  case Kind::FullIndexing: return "INDEXING";
  case Kind::Local: return "LOCAL";
  case Kind::Online: return "ONLINE";
  case Kind::Unusable: return "UNUSABLE";
  case Kind::PctFree: return "PCTFREE";
  case Kind::IniTrans: return "INITRANS";
  case Kind::ComputeStatistics: return "COMPUTE STATISTICS";
  case Kind::Force: return "FORCE";
  }
  return {};
}
std::string_view oracleIndexCompressionName(OracleIndexCompressionMode mode) {
  switch (mode) {
  case Compression::Disabled: return "NOCOMPRESS";
  case Compression::Prefix: return "COMPRESS";
  case Compression::AdvancedDefault: return "COMPRESS ADVANCED";
  case Compression::AdvancedLow: return "COMPRESS ADVANCED LOW";
  case Compression::AdvancedHigh: return "COMPRESS ADVANCED HIGH";
  }
  return {};
}

std::optional<OracleIndexSyntax::Option> Parser::oracleIndexOption(OracleIndexOperation operation, bool subpartition) {
  const auto begin = current().range.begin;
  OracleIndexSyntax::Option result{Kind::Online, {}, {}};
  const auto yesNo = [&](Kind kind, std::string_view yes) {
    result.kind = kind;
    result.value = eat(yes);
    if (!std::get<bool>(result.value)) take();
  };
  const auto number = [&](unsigned minimum, unsigned maximum, const char *message) {
    const auto value = ddlUnsignedInteger();
    if (value < minimum || value > maximum) fail(message, DiagnosticCode::InvalidQueryShape);
    return static_cast<unsigned>(value);
  };
  if (eat("TABLESPACE")) {
    result.kind = Kind::Tablespace;
    result.value = namePart();
  } else if (at("REVERSE") || at("NOREVERSE")) {
    if (operation == Operation::Create && at("NOREVERSE")) fail("NOREVERSE is an Oracle index rebuild option");
    yesNo(Kind::Reverse, "REVERSE");
  } else if (at("SORT") || at("NOSORT")) {
    yesNo(Kind::Sort, "SORT");
  } else if (at("LOGGING") || at("NOLOGGING")) {
    yesNo(Kind::Logging, "LOGGING");
  } else if (at("VISIBLE") || at("INVISIBLE")) {
    if (!context_.options.oracleAtLeast(11))
      fail("index visibility requires Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    yesNo(Kind::Visibility, "VISIBLE");
  } else if (eat("INDEXING")) {
    if (!context_.options.oracleAtLeast(12))
      fail("index coverage clauses require Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"FULL", "PARTIAL"};
    result.kind = Kind::FullIndexing;
    result.value = eat("FULL");
    if (!std::get<bool>(result.value)) expect("PARTIAL");
  } else if (at("PARALLEL") || at("NOPARALLEL")) {
    result.kind = Kind::Parallel;
    OracleIndexParallel parallel{Parallelism::Serial};
    if (eat("PARALLEL")) {
      parallel.mode = Parallelism::DefaultDegree;
      if (current().kind == TokenKind::Number) {
        parallel.mode = Parallelism::ExplicitDegree;
        parallel.degree = number(1, std::numeric_limits<int>::max(), "Oracle index parallel degree must be a positive integer");
      }
    } else expect("NOPARALLEL");
    result.value = parallel;
  } else if (at("COMPRESS") || at("NOCOMPRESS")) {
    result.kind = Kind::Compression;
    OracleIndexCompression options{Compression::Disabled, {}};
    if (eat("COMPRESS")) {
      options.mode = Compression::Prefix;
      if (completionNameAhead() && context_.options.oracleAtLeast(12)) nameCompletionProbe_->keywords = {"ADVANCED"};
      if (eat("ADVANCED")) {
        if (!context_.options.oracleAtLeast(12))
          fail("advanced index compression requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"LOW", "HIGH"};
        const bool release121 = context_.options.oracleMajor == 12 && context_.options.oracleReleaseUpdate == 1;
        if (at("HIGH") && release121)
          fail("advanced HIGH index compression requires Oracle 12.2 or later", DiagnosticCode::UnsupportedVersion);
        options.mode = eat("LOW") ? Compression::AdvancedLow
            : eat("HIGH") ? Compression::AdvancedHigh : Compression::AdvancedDefault;
      } else if (current().kind == TokenKind::Number) {
        options.prefix = number(1, 32, "Oracle index compression prefix must be between 1 and 32");
      }
    } else expect("NOCOMPRESS");
    result.value = options;
  } else if (eat("PCTFREE")) {
    result.kind = Kind::PctFree;
    result.value = number(0, 99, "Oracle index PCTFREE must be between 0 and 99");
  } else if (eat("INITRANS")) {
    result.kind = Kind::IniTrans;
    result.value = number(2, 255, "Oracle index INITRANS must be between 2 and 255");
  } else if (eat("LOCAL")) result.kind = Kind::Local;
  else if (eat("ONLINE")) result.kind = Kind::Online;
  else if (eat("UNUSABLE")) result.kind = Kind::Unusable;
  else if (eat("COMPUTE")) {
    expect("STATISTICS");
    result.kind = Kind::ComputeStatistics;
  } else if (eat("FORCE")) result.kind = Kind::Force;
  else return {};
  result.origin = {begin, previous().range.end};
  if (!optionAvailable(result.kind, operation, subpartition)) {
    context_.report(DiagnosticCode::InvalidQueryShape, result.origin,
                    "this Oracle index action does not accept " + std::string(oracleIndexOptionName(result.kind)));
    throw ParseFailure{};
  }
  return result;
}

void Parser::oracleIndexDdl(DdlSyntax &ddl, OracleIndexOperation operation) {
  auto index = std::make_shared<OracleIndexSyntax>();
  index->operation = operation;
  index->bitmap = ddl.oracleIndex && ddl.oracleIndex->bitmap;
  index->origin.begin = index->bitmap ? ddl.oracleIndex->origin.begin : previous().range.end;
  if (ddl.name.size() > 2 || ddl.indexedTable.size() > 2)
    fail("Oracle indexes and their tables permit at most a schema qualifier");
  const auto add = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.insert(
        nameCompletionProbe_->keywords.end(), words.begin(), words.end());
  };
  if (operation == Operation::Attributes) {
    if (ddl.ifExists && context_.options.oracleMajor == 23 && context_.options.oracleReleaseUpdate == 26)
      fail("Oracle 23.26 rejects IF EXISTS on ALTER INDEX", DiagnosticCode::UnsupportedVersion);
    add({"REBUILD", "COALESCE", "UNUSABLE", "RENAME TO", "ENABLE", "DISABLE", "MONITORING USAGE", "NOMONITORING USAGE"});
    if (eat("REBUILD")) {
      index->operation = Operation::Rebuild;
      add({"PARTITION", "SUBPARTITION"});
      index->subpartition = eat("SUBPARTITION");
      if (index->subpartition || eat("PARTITION")) index->partition = namePart();
    } else if (eat("RENAME")) {
      index->operation = Operation::Rename;
      add({"TO"});
      expect("TO");
      index->rename = namePart();
    } else if (eat("UNUSABLE")) index->operation = Operation::Unusable;
    else if (eat("COALESCE")) index->operation = Operation::Coalesce;
    else if (eat("ENABLE")) index->operation = Operation::Enable;
    else if (eat("DISABLE")) index->operation = Operation::Disable;
    else if (at("MONITORING") || at("NOMONITORING")) {
      index->operation = eat("MONITORING") ? Operation::Monitor : Operation::Unmonitor;
      if (index->operation == Operation::Unmonitor) expect("NOMONITORING");
      add({"USAGE"});
      expect("USAGE");
    }
  }
  const auto choices = [&](Kind kind, std::initializer_list<const char *> words) {
    if (completionNameAhead() && !option(*index, kind) &&
        optionAvailable(kind, index->operation, index->subpartition)) add(words);
  };
  for (;;) {
    choices(Kind::Tablespace, {"TABLESPACE"});
    if (!index->bitmap && !index->partition) {
      if (index->operation == Operation::Create) choices(Kind::Reverse, {"REVERSE"});
      else choices(Kind::Reverse, {"REVERSE", "NOREVERSE"});
    }
    if (!index->bitmap) {
      choices(Kind::Sort, {"SORT", "NOSORT"});
      choices(Kind::Compression, {"COMPRESS", "NOCOMPRESS"});
    } else choices(Kind::Compression, {"NOCOMPRESS"});
    choices(Kind::Parallel, {"PARALLEL", "NOPARALLEL"});
    choices(Kind::Logging, {"LOGGING", "NOLOGGING"});
    if (context_.options.oracleAtLeast(11)) choices(Kind::Visibility, {"VISIBLE", "INVISIBLE"});
    if (context_.options.oracleAtLeast(12)) choices(Kind::FullIndexing, {"INDEXING FULL", "INDEXING PARTIAL"});
    choices(Kind::Local, {"LOCAL"});
    choices(Kind::Online, {"ONLINE"});
    choices(Kind::Unusable, {"UNUSABLE"});
    choices(Kind::PctFree, {"PCTFREE"});
    choices(Kind::IniTrans, {"INITRANS"});
    choices(Kind::ComputeStatistics, {"COMPUTE STATISTICS"});
    choices(Kind::Force, {"FORCE"});
    auto parsed = oracleIndexOption(index->operation, index->subpartition);
    if (!parsed) break;
    checkStop(context_);
    if (option(*index, parsed->kind)) {
      context_.report(DiagnosticCode::InvalidQueryShape, parsed->origin,
                      "duplicate Oracle index " + std::string(oracleIndexOptionName(parsed->kind)) + " clause");
      throw ParseFailure{};
    }
    index->options.push_back(std::move(*parsed));
  }
  if (index->operation == Operation::Attributes && index->options.empty())
    fail("expected an Oracle index maintenance operation", DiagnosticCode::UnsupportedSyntax);
  index->origin.end = previous().range.end;
  if (index->bitmap || !index->options.empty() || operation == Operation::Attributes)
    ddl.oracleIndex = std::move(index);
}

void validateOracleIndex(Compilation &c, const ModelStatement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Index || c.dialect != Dialect::Oracle ||
      c.options.extension != SqlExtension::None) return;
  const auto &ddl = *statement.ddl;
  const auto index = ddl.oracleIndex;
  const auto report = [&](SourceRange origin, const char *message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, message);
  };
  if (statement.kind == StatementKind::Create && !ddl.oracleDomainIndex) {
    const auto maxKeys = index && index->bitmap ? 30U : 32U;
    if (ddl.keys.size() > maxKeys)
      report(statement.expressions.at(ddl.keys[maxKeys].expression).origin,
            index && index->bitmap ? "an Oracle bitmap index supports at most 30 keys" : "an Oracle index supports at most 32 keys");
    for (const auto &key : ddl.keys) {
      checkStop(c);
      const auto &expression = statement.expressions.at(key.expression);
      if (expression.kind != ExprKind::Name || !expression.binding) continue;
      const auto &binding = *expression.binding;
      const auto &table = statement.tables.at(binding.table).definition;
      if (!table || binding.column >= table->columns.size()) continue;
      const auto &type = table->columns[binding.column].sqlType;
      if (type && (type->flavor == "BLOB" || type->flavor == "CLOB" || type->flavor == "NCLOB" ||
          (type->opaqueName.size() == 1 && type->opaqueName.front() == "BFILE")))
        report(expression.origin, "an Oracle B-tree or bitmap key cannot be a LOB");
    }
  }
  if (!index) return;
  const auto reverse = option(*index, Kind::Reverse);
  const auto sort = option(*index, Kind::Sort);
  if (reverse && (index->bitmap || index->partition))
    report(reverse->origin, "bitmap indexes and individual index partitions cannot change key reversal");
  if (sort && !std::get<bool>(sort->value) && (reverse || index->bitmap || option(*index, Kind::Local)))
    report(sort->origin, "NOSORT is incompatible with reversed, bitmap or local indexes");
  if (const auto compression = option(*index, Kind::Compression)) {
    const auto &spec = std::get<OracleIndexCompression>(compression->value);
    if (index->bitmap && spec.mode != Compression::Disabled)
      report(compression->origin, "an Oracle bitmap index does not support key compression");
    if (index->operation == Operation::Create) {
      const auto keys = ddl.keys.size();
      const bool needsPrefix = spec.mode == Compression::Prefix || spec.mode == Compression::AdvancedLow;
      const auto maximum = keys - std::size_t(ddl.unique && keys != 0);
      if (needsPrefix && (!maximum || (spec.prefix && *spec.prefix > maximum)))
        report(compression->origin, "Oracle index compression prefix exceeds the available key columns");
    }
  }
  if (const auto visibility = option(*index, Kind::Visibility);
      visibility && index->operation == Operation::Attributes && index->options.size() > 1)
    report(visibility->origin, "ALTER INDEX visibility must be changed in a separate command");
  if (const auto coverage = option(*index, Kind::FullIndexing); coverage && ddl.unique && !std::get<bool>(coverage->value))
    report(coverage->origin, "an Oracle UNIQUE index cannot use INDEXING PARTIAL");
  if (const auto online = option(*index, Kind::Online); online && option(*index, Kind::Force))
    report(online->origin, "Oracle DROP INDEX cannot combine FORCE and ONLINE");
  if (index->operation == Operation::Create && !statement.tables.empty()) {
    const auto &table = statement.tables.front().definition;
    if (table && table->oraclePartitionMethod == OraclePartitionMethod::Unpartitioned &&
        (option(*index, Kind::Local) || option(*index, Kind::FullIndexing)))
      report(index->origin, "LOCAL and INDEXING require a partitioned Oracle table");
    if (table && table->sessionTemporary && index->bitmap)
      report(index->origin, "a temporary Oracle table cannot have a bitmap index");
  }
}
} // namespace quesail::sql::compiler
