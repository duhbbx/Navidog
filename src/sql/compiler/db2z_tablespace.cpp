#include "db2z_storage.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

Diagnostic invalid(SourceRange range, std::string message) {
  return {DiagnosticCode::InvalidQueryShape, range, std::move(message)};
}

template<class T>
std::optional<Diagnostic> checkRange(const std::optional<Db2zSpaceValue<T>> &option,
                                     T min, T max, std::string_view name) {
  if (!option || (option->value >= min && option->value <= max)) return {};
  return invalid(option->origin, "Db2 for z/OS " + std::string(name) + " requires a value between " +
                                std::to_string(min) + " and " + std::to_string(max));
}

std::optional<Diagnostic> checkSize(const std::optional<Db2zSpaceValue<std::uint64_t>> &size,
                                    bool powerOfTwo) {
  if (!size) return {};
  const auto n = size->value;
  if (!n || n > 1024)
    return invalid(size->origin, "Db2 for z/OS DSSIZE requires 1 to 1024 gigabytes");
  if (powerOfTwo && (n > 256 || (n & (n - 1)) != 0))
    return invalid(size->origin, "Db2 for z/OS absolute page numbering and PBG require a power-of-two DSSIZE up to 256G");
  return {};
}

std::optional<Diagnostic> checkTuning(const Db2zSpaceTuning &tuning, bool powerOfTwo, bool workFile) {
  if (auto error = checkSize(tuning.dataSetGigabytes, powerOfTwo)) return error;
  constexpr auto GbInKb = std::int64_t{1024} * 1024;
  if (auto error = checkRange<std::int64_t>(tuning.primaryKilobytes, -1, 1024 * GbInKb, "PRIQTY")) return error;
  if (tuning.primaryKilobytes && tuning.primaryKilobytes->value == 0)
    return invalid(tuning.primaryKilobytes->origin, "Db2 for z/OS PRIQTY requires -1 or a positive size");
  if (auto error = checkRange<std::int64_t>(tuning.secondaryKilobytes, -1, 200 * GbInKb, "SECQTY")) return error;
  if (auto error = checkRange<std::uint64_t>(tuning.freePage, 0, 255, "FREEPAGE")) return error;
  if (auto error = checkRange<std::uint64_t>(tuning.freePercent, 0, 99, "PCTFREE")) return error;
  if (auto error = checkRange<std::int64_t>(tuning.updateFreePercent, -1, 99, "PCTFREE FOR UPDATE")) return error;
  if (tuning.freePercent && tuning.updateFreePercent && tuning.updateFreePercent->value > 0 &&
      tuning.freePercent->value + static_cast<std::uint64_t>(tuning.updateFreePercent->value) > 99)
    return invalid(tuning.updateFreePercent->origin, "Db2 for z/OS PCTFREE and FOR UPDATE percentages must sum to at most 99");
  if (workFile) {
    if (tuning.freePage)
      return invalid(tuning.freePage->origin, "FREEPAGE is unavailable in a Db2 for z/OS work file table space");
    if (tuning.freePercent || tuning.updateFreePercent)
      return invalid(tuning.freePercent ? tuning.freePercent->origin : tuning.updateFreePercent->origin,
                     "PCTFREE is unavailable in a Db2 for z/OS work file table space");
    if (tuning.compression)
      return invalid(tuning.compression->origin, "COMPRESS is unavailable in a Db2 for z/OS work file table space");
  }
  if (tuning.allocation && tuning.allocation->owner == Db2zStorageOwner::User) {
    const auto &catalog = tuning.allocation->target;
    if (catalog.name.empty() || catalog.name.size() > 8)
      return invalid(catalog.origin, "Db2 for z/OS VCAT names require 1 to 8 bytes");
    if (tuning.primaryKilobytes || tuning.secondaryKilobytes || tuning.erase)
      return invalid(catalog.origin, "Db2 for z/OS VCAT cannot be combined with PRIQTY, SECQTY or ERASE");
  }
  return {};
}

} // namespace

std::optional<Diagnostic> Db2zScriptStorage::observeTableSpace(
    StatementKind kind, const Db2zIdentifier &name, const Db2zTableSpaceOptions &options) {
  const auto database = options.database.value_or(Db2zIdentifier{"DSNDB04", name.origin});
  if (database.name.empty() || database.name.size() > 8)
    return invalid(database.origin, "Db2 for z/OS database names require 1 to 8 bytes");
  if (name.name.empty() || name.name.size() > 8)
    return invalid(name.origin, "Db2 for z/OS table space names require 1 to 8 bytes");

  const bool create = kind == StatementKind::Create;
  const bool drop = kind == StatementKind::Drop;
  if (create && (database.name == "DSNDB06" || db2zImplicitDatabase(database.name)))
    return invalid(database.origin, "Db2 for z/OS cannot create an explicit table space in this system database");
  const auto db = databases_.find(database.name);
  if (db != databases_.end() && !db->second)
    return invalid(database.origin, "Db2 for z/OS database was dropped earlier in this script: " + database.name);

  const SpaceKey key{database.name, name.name};
  const auto found = spaces_.find(key);
  if (found != spaces_.end()) {
    if (create && found->second)
      return invalid(name.origin, "Db2 for z/OS table space already exists in this script");
    if (!create && !found->second)
      return invalid(name.origin, "Db2 for z/OS table space was dropped earlier in this script");
  }
  if (drop) {
    if (database.name == "DSNDB01" || database.name == "DSNDB06")
      return invalid(database.origin, "cannot drop a Db2 for z/OS system table space");
    spaces_.insert_or_assign(key, std::nullopt);
    return {};
  }

  const auto *dbOptions = db != databases_.end() ? &*db->second : nullptr;
  const auto workFile = dbOptions && dbOptions->workFile ? dbOptions->workFile
      : database.name == "DSNDB07" ? std::optional<bool>{true}
      : database.name == "DSNDB04" ? std::optional<bool>{false} : std::nullopt;
  auto next = found != spaces_.end() && found->second ? *found->second : TableSpace{};
  if (create) {
    next.layout = options.layout;
    next.logged = true;
    if (dbOptions && database.name != "DSNDB04") next.encoding = dbOptions->encoding;
  }
  if (options.encoding) next.encoding = options.encoding->scheme;
  if (options.logged) {
    if (database.name == "DSNDB06" || workFile.value_or(false))
      return invalid(options.logged->origin, "LOGGED and NOT LOGGED are unavailable in this Db2 for z/OS system table space");
    next.logged = options.logged->value;
  }

  const auto pool = options.bufferPool ? options.bufferPool
      : create && dbOptions ? dbOptions->bufferPool : std::nullopt;
  if (pool) {
    const auto pageSize = db2zBufferPoolPageSize(pool->name);
    if (!pageSize) return invalid(pool->origin, "unknown Db2 for z/OS buffer pool: " + pool->name);
    if (workFile.value_or(false) && (pageSize == 8 || pageSize == 16))
      return invalid(pool->origin, "a Db2 for z/OS work file table space requires a 4K or 32K buffer pool");
    next.pageSize = pageSize;
  }
  const bool growth = next.layout == Db2zSpaceLayout::Growth;
  const bool range = next.layout == Db2zSpaceLayout::Range;
  if (workFile.value_or(false) && range)
    return invalid(name.origin, "a Db2 for z/OS work file table space requires partition-by-growth");
  if (options.workUse && (workFile == false || range))
    return invalid(options.workUse->origin, "FOR SORT and FOR DGTT require a Db2 for z/OS work file PBG table space");
  if (workFile.value_or(false) && (options.encoding || options.ccsid))
    return invalid(options.encoding ? options.encoding->origin : options.ccsid->origin,
                   "CCSID is unavailable in a Db2 for z/OS work file table space");
  if (options.pageNumbering && growth)
    return invalid(options.pageNumbering->origin, "Db2 for z/OS PAGENUM applies only to partition-by-range table spaces");
  if (options.pageNumbering && create) next.pageNumbering = options.pageNumbering->value;

  if (auto error = checkRange<std::uint64_t>(options.initialPartitions, 1, 4096, "NUMPARTS")) return error;
  if (auto error = checkRange<std::uint64_t>(options.maxPartitions, 1, 4096, "MAXPARTITIONS")) return error;
  if (auto error = checkRange<std::uint64_t>(options.maxRows, 1, 255, "MAXROWS")) return error;
  if (auto error = checkRange<std::uint64_t>(options.insertAlgorithm, 0, 2, "INSERT ALGORITHM")) return error;
  if (options.segmentPages && (options.segmentPages->value < 4 || options.segmentPages->value > 64 ||
                              options.segmentPages->value % 4 != 0))
    return invalid(options.segmentPages->origin, "Db2 for z/OS SEGSIZE requires a multiple of 4 between 4 and 64");
  if (options.initialPartitions) next.initialPartitions = options.initialPartitions->value;
  if (options.maxPartitions) {
    if (range)
      return invalid(options.maxPartitions->origin, "Db2 for z/OS MAXPARTITIONS applies to partition-by-growth table spaces");
    next.maxPartitions = options.maxPartitions->value;
  }
  if (next.initialPartitions && next.maxPartitions && *next.initialPartitions > *next.maxPartitions)
    return invalid(options.maxPartitions ? options.maxPartitions->origin : name.origin,
                   "Db2 for z/OS NUMPARTS cannot exceed MAXPARTITIONS");

  if (options.lockSize && options.lockSize->value == Db2zLockSize::Table &&
      (options.initialPartitions || options.maxPartitions))
    return invalid(options.lockSize->origin, "LOCKSIZE TABLE is only an alias without NUMPARTS or MAXPARTITIONS");
  const bool spaceLock = options.lockSize &&
      (options.lockSize->value == Db2zLockSize::Space || options.lockSize->value == Db2zLockSize::Table);
  if (options.lockMax) {
    const auto max = options.lockMax->value;
    if (max && *max > 2147483647)
      return invalid(options.lockMax->origin, "Db2 for z/OS LOCKMAX exceeds its 32-bit integer range");
    if (spaceLock && max != 0)
      return invalid(options.lockMax->origin, "Db2 for z/OS LOCKSIZE TABLESPACE requires LOCKMAX 0 or omission");
  }
  if (spaceLock && options.lockPart && options.lockPart->value)
    return invalid(options.lockPart->origin, "Db2 for z/OS LOCKPART YES conflicts with LOCKSIZE TABLESPACE");

  const bool powerOfTwo = growth || next.pageNumbering == Db2zPageNumbering::Absolute;
  if (auto error = checkTuning(options.tuning, powerOfTwo, workFile.value_or(false))) return error;
  if (options.tuning.dataSetGigabytes) next.dataSetSize = options.tuning.dataSetGigabytes->value;
  if (powerOfTwo && next.dataSetSize) {
    // Use the largest plausible page size when the subsystem buffer pool is unknown.
    const auto pageSize = next.pageSize ? next.pageSize : 32;
    const auto capacity = std::min<std::uint64_t>(4096, pageSize * 4096 / *next.dataSetSize);
    const auto partitions = growth ? next.maxPartitions : next.initialPartitions;
    if (partitions && *partitions > capacity)
      return invalid(options.tuning.dataSetGigabytes ? options.tuning.dataSetGigabytes->origin : name.origin,
                     "Db2 for z/OS partition count exceeds the limit for this buffer pool and DSSIZE");
  }

  const auto groupFor = [&](const Db2zSpaceAllocation &allocation, std::optional<std::string> &group)
      -> std::optional<Diagnostic> {
    if (allocation.owner == Db2zStorageOwner::User) {
      if (growth)
        return invalid(allocation.target.origin, "Db2 for z/OS partition-by-growth does not support USING VCAT");
      group.reset();
      return {};
    }
    if (auto error = checkGroup(allocation.target)) return error;
    group = allocation.target.name;
    return {};
  };
  if (options.tuning.allocation) {
    if (auto error = groupFor(*options.tuning.allocation, next.group)) return error;
  } else if (create) {
    std::optional<Db2zIdentifier> group;
    if (dbOptions) group = dbOptions->storageGroup;
    else if (database.name == "DSNDB04") group = Db2zIdentifier{"SYSDEFLT", name.origin};
    if (group) {
      group->origin = name.origin;
      if (auto error = checkGroup(*group)) return error;
      next.group = group->name;
    }
  }

  if (growth && !options.partitions.empty())
    return invalid(options.partitions.front().number.origin, "explicit PARTITION options require a Db2 for z/OS range table space");
  for (const auto &partition : options.partitions) {
    const auto &number = partition.number;
    const auto &tuning = partition.tuning;
    if (!number.value || number.value > next.initialPartitions.value_or(4096))
      return invalid(number.origin, "Db2 for z/OS table space partition number is out of range");
    if (auto error = checkTuning(tuning, false, workFile.value_or(false))) return error;
    if (tuning.dataSetGigabytes) {
      const auto &size = *tuning.dataSetGigabytes;
      if (next.pageNumbering == Db2zPageNumbering::Absolute)
        return invalid(size.origin, "partition-level DSSIZE requires Db2 for z/OS PAGENUM RELATIVE");
      const auto previous = next.partitionSizes.find(number.value);
      if (!create && ((previous != next.partitionSizes.end() && size.value < previous->second) ||
                      (previous == next.partitionSizes.end() && next.dataSetSize && size.value < *next.dataSetSize)))
        return invalid(size.origin, "ALTER PARTITION DSSIZE cannot decrease the current Db2 for z/OS partition size");
      next.partitionSizes.insert_or_assign(number.value, size.value);
    } else if (create) {
      next.partitionSizes.erase(number.value); // Later duplicate definitions replace the earlier partition options.
    }
    if (tuning.allocation) {
      std::optional<std::string> group;
      if (auto error = groupFor(*tuning.allocation, group)) return error;
      if (group) next.partitionGroups.insert_or_assign(number.value, std::move(*group));
      else next.partitionGroups.erase(number.value);
    } else if (create) {
      next.partitionGroups.erase(number.value);
    }
  }
  // These DDL changes can remain pending until REORG. Later checks must not assume the requested state.
  if (!create && (options.pageNumbering || options.dropPendingChanges)) next.pageNumbering.reset();
  if (!create && (options.tuning.dataSetGigabytes || options.dropPendingChanges)) next.dataSetSize.reset();
  if (!create && (options.bufferPool || options.dropPendingChanges)) next.pageSize = 0;
  spaces_.insert_or_assign(key, std::move(next));
  return {};
}

std::optional<Diagnostic> Db2zScriptStorage::checkTable(const Db2zTableOptions &table, const ModelDdl &ddl) const {
  const TableSpace *space = nullptr;
  if (table.location) {
    const auto &location = *table.location;
    const auto &database = location.database;
    const auto &target = location.target;
    if (target && (target->name.empty() || target->name.size() > 8))
      return invalid(target->origin, "Db2 for z/OS physical names require 1 to 8 bytes");
    if (database) {
      if (database->name.empty() || database->name.size() > 8)
        return invalid(database->origin, "Db2 for z/OS database names require 1 to 8 bytes");
      const auto found = databases_.find(database->name);
      if (found != databases_.end() && !found->second)
        return invalid(database->origin, "Db2 for z/OS database was dropped earlier in this script: " + database->name);
      if (database->name == "DSNDB06" || database->name == "DSNDB07" || db2zImplicitDatabase(database->name) ||
          (found != databases_.end() && found->second->workFile.value_or(false)))
        return invalid(database->origin, "Db2 for z/OS base tables cannot be placed in this system database");
      if (target) {
        const auto defined = spaces_.find({database->name, target->name});
        if (defined != spaces_.end()) {
          if (!defined->second) return invalid(target->origin, "Db2 for z/OS table space was dropped earlier in this script");
          space = &*defined->second;
        }
      }
    }
    if (location.kind == Db2zTableLocation::Kind::TableSpace && table.logged)
      return invalid(table.logged->origin, "a Db2 for z/OS table in an explicit table space inherits its logging");
  }
  if (table.encoding && space && space->encoding && table.encoding->scheme != *space->encoding)
    return invalid(table.encoding->origin, "Db2 for z/OS table encoding must match the table space encoding");
  if (table.dataCapture && table.dataCapture->value &&
      ((table.logged && !table.logged->value) || (space && space->logged == false)))
    return invalid(table.dataCapture->origin, "Db2 for z/OS DATA CAPTURE CHANGES requires a logged table space");
  if (table.obid && table.obid->value <= 1)
    return invalid(table.obid->origin, "Db2 for z/OS OBID must be greater than 1");
  if (table.editProcedure) {
    const auto &edit = *table.editProcedure;
    const bool attributes = !edit.rowAttributes || edit.rowAttributes->value;
    for (const auto &column : ddl.definitions) {
      const auto type = column.type.name.size() == 1 ? column.type.name.front() : std::string{};
      const bool lob = type == "BLOB" || type == "CLOB" || type == "DBCLOB" || type == "BINARY LARGE OBJECT" ||
                       type == "CHARACTER LARGE OBJECT" || type == "CHAR LARGE OBJECT";
      if (lob || (attributes && (type == "ROWID" || type == "XML" || column.identity != IdentityKind::None)))
        return invalid(column.origin, "Db2 for z/OS EDITPROC is incompatible with the column type or identity attribute");
      if (attributes && column.name.size() > 18 && std::all_of(column.name.begin(), column.name.end(),
            [](unsigned char c) { return c < 128; }))
        return invalid(column.origin, "Db2 for z/OS EDITPROC WITH ROW ATTRIBUTES limits column names to 18 EBCDIC characters");
    }
  }
  return {};
}

} // namespace quesail::sql::compiler
