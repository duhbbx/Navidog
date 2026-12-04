#include "sqlserver_control_flow.hpp"

#include <algorithm>
#include <map>

namespace navidog::sql::compiler {
namespace {
enum class PathState { Active, Returned, Broken, Continued, Thrown, Unknown };
struct ResultShape {
  std::shared_ptr<const TableDefinition> output;
  std::optional<Diagnostic> conflict = {};
};
struct Path {
  PathState state = PathState::Active;
  std::vector<ResultShape> results;
  SourceRange branch;
};
struct DescriptionLimit {};

template<class T> bool different(const std::optional<T> &a, const std::optional<T> &b) {
  return a && b && *a != *b;
}
bool differentNativeType(const SqlType &a, const SqlType &b) {
  const bool generic = a.family == TypeFamily::String || b.family == TypeFamily::String ||
      a.family == TypeFamily::Bytes || b.family == TypeFamily::Bytes;
  return (a.family != b.family && !generic) || different(a.bits, b.bits) ||
      different(a.precision, b.precision) || different(a.scale, b.scale) ||
      different(a.unsignedInteger, b.unsignedInteger) || different(a.nationalCharacter, b.nationalCharacter) ||
      (a.timeZone != TimeZoneKind::Unknown && b.timeZone != TimeZoneKind::Unknown && a.timeZone != b.timeZone) ||
      (!a.collation.empty() && !b.collation.empty() && a.collation != b.collation) ||
      (!a.flavor.empty() && !b.flavor.empty() && a.flavor != "max" && b.flavor != "max" && a.flavor != b.flavor) ||
      ((a.family == TypeFamily::Character || a.family == TypeFamily::Binary) && different(a.length, b.length));
}
struct MergedType {
  std::shared_ptr<const SqlType> type;
  bool conflict = false;
};
MergedType mergeType(const std::shared_ptr<const SqlType> &left, const std::shared_ptr<const SqlType> &right) {
  if (!left || !right || left->family == TypeFamily::Unknown || right->family == TypeFamily::Unknown)
    return {};
  auto a = *left, b = *right;
  const auto nullable = a.nullability == Nullability::NotNull && b.nullability == Nullability::NotNull
      ? Nullability::NotNull : Nullability::Nullable;
  a.nullability = b.nullability = nullable;
  if (a == b) return {std::make_shared<const SqlType>(std::move(a))};

  const bool varying = a.family == b.family &&
      (a.family == TypeFamily::VarCharacter || a.family == TypeFamily::VarBinary);
  if (varying && (a.length || a.flavor == "max") && (b.length || b.flavor == "max")) {
    auto x = a, y = b;
    x.length.reset();
    y.length.reset();
    if (x.flavor == "max") x.flavor.clear();
    if (y.flavor == "max") y.flavor.clear();
    if (x == y) {
      if (a.flavor == "max" || b.flavor == "max") {
        x.length.reset();
        x.flavor = "max";
      } else {
        x.length = std::max(*a.length, *b.length);
      }
      return {std::make_shared<const SqlType>(std::move(x))};
    }
  }
  return {nullptr, differentNativeType(a, b)};
}

class Description {
  const SqlServerControlBatch &batch;
  const LanguageOptions &options;
  std::size_t work = 0;
  using Paths = std::vector<Path>;
  static constexpr std::size_t maxStates = 64;

  void charge(std::size_t newWork = 1) {
    work += newWork;
    if (work > 120000 || (options.shouldStop && options.shouldStop())) throw DescriptionLimit{};
  }
  static ResultShape conflict(SourceRange range, std::string message) {
    return {nullptr, Diagnostic{DiagnosticCode::DynamicSqlRuntime, range, std::move(message)}};
  }
  ResultShape mergeShape(const ResultShape &a, const ResultShape &b, SourceRange range) {
    if (a.conflict) return a;
    if (b.conflict) return b;
    if (a.output == b.output) return a;
    if (!a.output->arityKnown || !b.output->arityKnown) {
      auto shape = std::make_shared<TableDefinition>();
      shape->arityKnown = shape->complete = false;
      return {std::move(shape)};
    }
    if (a.output->columns.size() != b.output->columns.size())
      return conflict(range, "possible SQL Server result sets have different column counts");

    charge(a.output->columns.size());
    auto shape = std::make_shared<TableDefinition>();
    shape->complete = a.output->complete && b.output->complete;
    shape->columns.reserve(a.output->columns.size());
    for (std::size_t i = 0; i < a.output->columns.size(); ++i) {
      const auto &left = a.output->columns[i], &right = b.output->columns[i];
      const auto type = mergeType(left.sqlType, right.sqlType);
      if (type.conflict)
        return conflict(range, "SQL Server result column " + std::to_string(i + 1) +
                               " has incompatible types across control paths");
      ColumnDefinition column;
      if (left.name == right.name) column.name = left.name;
      column.sqlType = type.type;
      column.type = type.type ? valueCategory(*type.type) : ValueType::Unknown;
      column.nonNullKnown = type.type && type.type->nullability == Nullability::NotNull;
      shape->columns.push_back(std::move(column));
    }
    return {std::move(shape)};
  }
  void join(Paths &left, Paths right, SourceRange branch) {
    std::map<std::pair<PathState, std::size_t>, std::size_t> offsets;
    for (std::size_t i = 0; i < left.size(); ++i)
      offsets.emplace(std::make_pair(left[i].state, left[i].results.size()), i);
    for (auto &path : right) {
      charge(path.results.size() + 1);
      const auto key = std::make_pair(path.state, path.results.size());
      const auto [entry, inserted] = offsets.emplace(key, left.size());
      if (inserted) {
        if (left.size() >= maxStates) throw DescriptionLimit{};
        left.push_back(std::move(path));
      } else {
        auto &existing = left[entry->second];
        for (std::size_t i = 0; i < path.results.size(); ++i)
          existing.results[i] = mergeShape(existing.results[i], path.results[i], branch);
      }
    }
  }
  Path applyEffect(const Path &prefix, const Path &effect, SourceRange branch) {
    const auto count = prefix.results.size() + effect.results.size();
    if (count > options.limits.statements) throw DescriptionLimit{};
    charge(count + 1);
    Path result{effect.state, prefix.results, branch};
    result.results.insert(result.results.end(), effect.results.begin(), effect.results.end());
    return result;
  }
  void joinEffects(Paths &paths, const Path &prefix, const Paths &effects, SourceRange branch) {
    Paths candidates;
    candidates.reserve(effects.size());
    for (const auto &effect : effects) candidates.push_back(applyEffect(prefix, effect, branch));
    join(paths, std::move(candidates), branch);
  }
  void loop(const ProceduralAstNode &node, Paths &paths, bool guarded) {
    // Compute one possible iteration once. The condition may be false initially
    // or after an iteration, so the incoming zero-iteration paths stay live.
    Paths iteration(1);
    visit(node.children, iteration, guarded);
    const SourceRange branch{node.origin.begin, node.origin.begin + 5};
    for (auto &effect : iteration) {
      if (effect.state == PathState::Broken) {
        effect.state = PathState::Active;
      } else if (effect.state == PathState::Active || effect.state == PathState::Continued) {
        // A repeating iteration can emit additional results. Keep its known
        // prefix without assigning fixed positions to later result sets.
        effect.state = effect.results.empty() ? PathState::Active : PathState::Unknown;
      }
    }
    Paths alternatives;
    for (const auto &prefix : paths) {
      if (prefix.state != PathState::Active) continue;
      joinEffects(alternatives, prefix, iteration, branch);
    }
    join(paths, std::move(alternatives), branch);
  }
  void tryCatch(const ProceduralAstNode &node, Paths &paths, bool guarded) {
    const SourceRange branch{node.origin.begin, node.origin.begin + 5};
    Paths attempted(1), handler(1);
    visit(node.children, attempted, true);
    visit(node.otherwise, handler, guarded);
    // SQL Server describes the CATCH even when it cannot prove that a TRY
    // statement will raise an error. An explicit THROW also carries any
    // result sets emitted before it into the handler.
    Paths outcomes = handler, completed;
    for (auto &effect : attempted) {
      if (effect.state == PathState::Thrown)
        joinEffects(outcomes, effect, handler, branch);
      else
        completed.push_back(std::move(effect));
    }
    join(outcomes, std::move(completed), branch);
    Paths after;
    for (auto &path : paths)
      if (path.state != PathState::Active) after.push_back(std::move(path));
    for (const auto &path : paths)
      if (path.state == PathState::Active) joinEffects(after, path, outcomes, branch);
    paths = std::move(after);
  }
  void visit(const std::vector<std::uint32_t> &nodes, Paths &paths, bool guarded = false) {
    for (const auto child : nodes) {
      charge(paths.size());
      const auto &node = batch.procedure.ast.nodes.at(child);
      if (node.kind == ProceduralKind::Block) {
        visit(node.children, paths, guarded);
        continue;
      }
      if (node.kind == ProceduralKind::If) {
        Paths alternative;
        const SourceRange branch{node.origin.begin, node.origin.begin + 2};
        for (auto &path : paths) {
          if (path.state != PathState::Active) continue;
          path.branch = branch;
          alternative.push_back(path);
        }
        visit(node.children, paths, guarded);
        visit(node.otherwise, alternative, guarded);
        join(paths, std::move(alternative), branch);
        continue;
      }
      if (node.kind == ProceduralKind::While) {
        loop(node, paths, guarded);
        continue;
      }
      if (node.kind == ProceduralKind::TsqlTryCatch) {
        tryCatch(node, paths, guarded);
        continue;
      }
      if (node.kind == ProceduralKind::Declare || node.kind == ProceduralKind::Assign ||
          node.kind == ProceduralKind::SqlServerTableDeclaration || node.kind == ProceduralKind::SetNoCountOn ||
          node.kind == ProceduralKind::SetNoCountOff) continue;
      Paths interrupted;
      for (auto &path : paths) {
        if (path.state != PathState::Active) continue;
        if (node.kind == ProceduralKind::Return) {
          path.state = PathState::Returned;
          continue;
        }
        if (node.kind == ProceduralKind::TsqlThrow || node.kind == ProceduralKind::Rethrow) {
          path.state = PathState::Thrown;
          continue;
        }
        if (node.kind == ProceduralKind::Exit || node.kind == ProceduralKind::Continue) {
          path.state = node.kind == ProceduralKind::Exit ? PathState::Broken : PathState::Continued;
          continue;
        }
        const auto *leaf = batch.leafResults.at(child).get();
        if (leaf) {
          bool uncertainSession = false;
          const auto &code = batch.procedure.model.nodes.at(child).code;
          for (const auto root : code.roots)
            if (const auto &setting = code.at(root - 1).sqlServerSet)
              uncertainSession |= std::any_of(setting->options.begin(), setting->options.end(), [](auto option) {
                return option != SqlServerSetOption::NoCount && option != SqlServerSetOption::StatisticsIo &&
                       option != SqlServerSetOption::StatisticsTime;
              });
          if (!uncertainSession) {
            if (path.results.size() + leaf->resultSets.size() > options.limits.statements)
              throw DescriptionLimit{};
            for (const auto &shape : leaf->resultSets) path.results.push_back({shape});
            if (guarded && !leaf->resultSets.empty()) {
              // An error may arrive after the server starts a result set.
              charge(path.results.size() + 1);
              interrupted.push_back({PathState::Thrown, path.results, node.origin});
            }
            if (leaf->resultCountKnown) continue;
          }
        }
        // Runtime calls and session changes can alter the later descriptors.
        path.state = PathState::Unknown;
      }
      if (!interrupted.empty()) join(paths, std::move(interrupted), node.origin);
    }
  }

public:
  Description(const SqlServerControlBatch &batch, const LanguageOptions &options)
      : batch(batch), options(options) {}
  SqlServerBatchAnalysis run() {
    Paths paths(1);
    const auto &body = batch.procedure.ast.nodes.at(batch.procedure.ast.body);
    visit(body.children, paths);

    SqlServerBatchAnalysis result;
    const auto common = paths.front().results.size();
    result.resultCountKnown = std::all_of(paths.begin(), paths.end(), [&](const auto &path) {
      return path.state != PathState::Unknown && path.results.size() == common;
    });
    for (std::size_t i = 0; i < options.limits.statements; ++i) {
      if (std::any_of(paths.begin(), paths.end(), [&](const auto &path) {
            return path.state == PathState::Unknown && path.results.size() <= i;
          })) break;
      std::optional<ResultShape> merged;
      for (const auto &path : paths) {
        if (path.results.size() <= i) continue;
        const auto branch = path.branch.end ? path.branch : body.origin;
        merged = merged ? mergeShape(*merged, path.results[i], branch) : path.results[i];
      }
      if (!merged) break;
      if (merged->conflict) {
        result.resultCountKnown = false;
        result.advisories.push_back(std::move(*merged->conflict));
        break;
      }
      result.resultSets.push_back(std::move(merged->output));
    }
    return result;
  }
};
}

SqlServerBatchAnalysis describeSqlServerControlBatch(const SqlServerControlBatch &batch,
                                                     const LanguageOptions &options) {
  if (!batch.procedure.ok() || batch.leafResults.empty()) return {};
  try {
    return Description(batch, options).run();
  } catch (const DescriptionLimit &) {
    return {};
  }
}
}
