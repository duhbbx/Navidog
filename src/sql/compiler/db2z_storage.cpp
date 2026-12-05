#include "db2z_storage.hpp"
#include <algorithm>
#include <charconv>
#include <numeric>
#include <set>

namespace navidog::sql::compiler {
namespace {

Diagnostic invalid(SourceRange range, std::string message) {
  return {DiagnosticCode::InvalidQueryShape, range, std::move(message)};
}

struct CcsidPair {
  unsigned basic, euro;
  Db2zEncoding encoding;
};

constexpr CcsidPair ccsids[]{
    {37, 1140, Db2zEncoding::Ebcdic}, {273, 1141, Db2zEncoding::Ebcdic},
    {277, 1142, Db2zEncoding::Ebcdic}, {278, 1143, Db2zEncoding::Ebcdic},
    {280, 1144, Db2zEncoding::Ebcdic}, {284, 1145, Db2zEncoding::Ebcdic},
    {285, 1146, Db2zEncoding::Ebcdic}, {297, 1147, Db2zEncoding::Ebcdic},
    {500, 1148, Db2zEncoding::Ebcdic}, {871, 1149, Db2zEncoding::Ebcdic},
    {850, 858, Db2zEncoding::Ascii}, {874, 4970, Db2zEncoding::Ascii},
    {1250, 5346, Db2zEncoding::Ascii}, {1251, 5347, Db2zEncoding::Ascii},
    {1252, 5348, Db2zEncoding::Ascii}, {1253, 5349, Db2zEncoding::Ascii},
    {1254, 5350, Db2zEncoding::Ascii}, {1255, 5351, Db2zEncoding::Ascii},
    {1256, 5352, Db2zEncoding::Ascii}, {1257, 5353, Db2zEncoding::Ascii}
};

std::optional<Diagnostic> checkVolumes(const std::vector<Db2zIdentifier> &volumes, std::size_t limit) {
  if (volumes.size() > limit)
    return invalid(volumes[limit].origin, "too many volume identifiers in Db2 for z/OS VOLUMES");
  std::set<std::string_view> named;
  for (const auto &volume : volumes) {
    if (volume.name.empty() || volume.name.size() > 6)
      return invalid(volume.origin, "Db2 for z/OS volume serial numbers require 1 to 6 bytes");
    if ((volume.name == "*") != (volumes.front().name == "*"))
      return invalid(volume.origin, "cannot mix named Db2 for z/OS volumes with SMS asterisks");
    if (volume.name != "*" && !named.insert(volume.name).second)
      return invalid(volume.origin, "duplicate Db2 for z/OS volume: " + volume.name);
  }
  return {};
}

} // namespace

bool db2zImplicitDatabase(std::string_view name) {
  return name.size() == 8 && name.substr(0, 3) == "DSN" &&
      std::all_of(name.begin() + 3, name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

unsigned db2zBufferPoolPageSize(std::string_view name) {
  const auto inRange = [&](std::string_view prefix, unsigned first, unsigned last) {
    if (name.substr(0, prefix.size()) != prefix || name.size() == prefix.size()) return false;
    auto suffix = name.substr(prefix.size());
    if (suffix.size() > 1 && suffix.front() == '0') return false;
    unsigned n = 0;
    const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), n);
    return ec == std::errc{} && ptr == suffix.data() + suffix.size() && n >= first && n <= last;
  };
  if (inRange("BP", 0, 49)) return 4;
  if (inRange("BP8K", 0, 9)) return 8;
  if (inRange("BP16K", 0, 9)) return 16;
  if (name == "BP32K" || inRange("BP32K", 1, 9)) return 32;
  return 0;
}

std::optional<Diagnostic> Db2zScriptStorage::observe(const ModelStatement &statement) {
  const auto &command = *statement.db2zStorage;
  if (const auto *options = std::get_if<Db2zDatabaseOptions>(&command.options))
    return observeDatabase(statement.kind, command.name, *options);
  if (const auto *options = std::get_if<Db2zStorageGroupOptions>(&command.options))
    return observeStorageGroup(statement.kind, command.name, *options);
  return observeTableSpace(statement.kind, command.name, std::get<Db2zTableSpaceOptions>(command.options));
}

std::optional<Diagnostic> Db2zScriptStorage::observeDatabase(
    StatementKind kind, const Db2zIdentifier &name, const Db2zDatabaseOptions &options) {
  if (name.name.empty() || name.name.size() > 8)
    return invalid(name.origin, "Db2 for z/OS database names require 1 to 8 bytes");
  const bool create = kind == StatementKind::Create;
  const bool drop = kind == StatementKind::Drop;
  if (!drop && db2zImplicitDatabase(name.name))
    return invalid(name.origin, "reserved implicit Db2 for z/OS database name: " + name.name);
  if (create && name.name.compare(0, 5, "DSNDB") == 0 && (name.name != "DSNDB07" || !options.workFile))
    return invalid(name.origin, "reserved Db2 for z/OS database name: " + name.name);

  const auto found = databases_.find(name.name);
  if (found != databases_.end()) {
    if (create && found->second)
      return invalid(name.origin, "Db2 for z/OS database already exists in this script: " + name.name);
    if (!create && !found->second)
      return invalid(name.origin, "Db2 for z/OS database was dropped earlier in this script: " + name.name);
  }
  if (drop) {
    if (name.name == "DSNDB01" || name.name == "DSNDB04" || name.name == "DSNDB06")
      return invalid(name.origin, "cannot drop a system Db2 for z/OS database: " + name.name);
    databases_.insert_or_assign(name.name, std::nullopt);
    for (auto space = spaces_.lower_bound({name.name, {}});
         space != spaces_.end() && space->first.first == name.name; ++space)
      space->second.reset();
    return {};
  }

  auto next = found != databases_.end() && found->second ? *found->second : Database{};
  if (create || name.name == "DSNDB07")
    next.workFile = options.workFile.has_value() || name.name == "DSNDB07";
  if (options.member) {
    if (options.member->name.empty() || options.member->name.size() > 8)
      return invalid(options.member->origin, "Db2 for z/OS member names require 1 to 8 bytes");
    for (const auto &[db, state] : databases_)
      if (db != name.name && state && state->member == options.member->name)
        return invalid(options.member->origin, "Db2 for z/OS member already has a work file database in this script");
    next.member = options.member->name;
  }
  for (const auto *pool : {&options.bufferPool, &options.indexBufferPool}) {
    if (!*pool) continue;
    const auto pageSize = db2zBufferPoolPageSize((*pool)->name);
    if (!pageSize)
      return invalid((*pool)->origin, "unknown Db2 for z/OS buffer pool: " + (*pool)->name);
    if (pool == &options.bufferPool && next.workFile.value_or(false) && (pageSize == 8 || pageSize == 16))
      return invalid((*pool)->origin, "a Db2 for z/OS work file database requires a 4K or 32K data buffer pool");
  }
  if (options.storageGroup) {
    if (auto error = checkGroup(*options.storageGroup)) return error;
    next.storageGroup = options.storageGroup;
  } else if (create) {
    next.storageGroup = Db2zIdentifier{"SYSDEFLT", name.origin};
  }
  if (options.bufferPool) next.bufferPool = options.bufferPool;
  if (next.workFile.value_or(false) && (options.encoding || options.ccsid))
    return invalid(options.encoding ? options.encoding->origin : options.ccsid->origin,
                   "CCSID is unavailable for a Db2 for z/OS work file database");
  if (options.encoding) next.encoding = options.encoding->scheme;
  if (options.ccsid) {
    const auto &page = *options.ccsid;
    const auto pair = std::find_if(std::begin(ccsids), std::end(ccsids), [&](const auto &entry) {
      return entry.basic == page.number || entry.euro == page.number;
    });
    if (pair == std::end(ccsids))
      return invalid(page.origin, "Db2 for z/OS ALTER DATABASE CCSID requires a documented Euro conversion pair");
    if ((next.encoding && *next.encoding != pair->encoding) ||
        (next.ccsid && *next.ccsid != pair->basic && *next.ccsid != pair->euro))
      return invalid(page.origin, "ALTER DATABASE CCSID is incompatible with the current Db2 for z/OS database encoding");
    next.ccsid = page.number;
    next.encoding = pair->encoding;
  }
  databases_.insert_or_assign(name.name, std::move(next));
  return {};
}

std::optional<Diagnostic> Db2zScriptStorage::checkGroup(const Db2zIdentifier &group) const {
  if (group.name.empty() || group.name.size() > 128)
    return invalid(group.origin, "Db2 for z/OS storage group names require 1 to 128 bytes");
  const auto state = groups_.find(group.name);
  if (state != groups_.end() && !state->second)
    return invalid(group.origin, "Db2 for z/OS storage group was dropped earlier in this script: " + group.name);
  return {};
}

std::optional<Diagnostic> Db2zScriptStorage::observeStorageGroup(
    StatementKind kind, const Db2zIdentifier &name, const Db2zStorageGroupOptions &options) {
  if (name.name.empty() || name.name.size() > 128)
    return invalid(name.origin, "Db2 for z/OS storage group names require 1 to 128 bytes");
  const bool create = kind == StatementKind::Create;
  const auto found = groups_.find(name.name);
  if (found != groups_.end()) {
    if (create && found->second)
      return invalid(name.origin, "Db2 for z/OS storage group already exists in this script: " + name.name);
    if (!create && !found->second)
      return invalid(name.origin, "Db2 for z/OS storage group was dropped earlier in this script: " + name.name);
  }
  if (kind == StatementKind::Drop) {
    for (const auto &[space, state] : spaces_) {
      if (!state) continue;
      const auto &partitions = state->partitionGroups;
      if (state->group == name.name ||
          std::any_of(partitions.begin(), partitions.end(), [&](const auto &part) { return part.second == name.name; }))
        return invalid(name.origin, "Db2 for z/OS storage group is used by table space " + space.first + "." + space.second);
    }
    groups_.insert_or_assign(name.name, std::nullopt);
    return {};
  }

  for (const auto *value : {&options.catalog, &options.dataClass, &options.managementClass, &options.storageClass})
    if (*value && ((*value)->name.empty() || (*value)->name.size() > 8))
      return invalid((*value)->origin, "Db2 for z/OS catalog and SMS class names require 1 to 8 bytes");
  if (options.keyLabel && !options.keyLabel->name.empty()) {
    const auto &label = *options.keyLabel;
    const auto letter = [](unsigned char c) {
      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '#' || c == '@' || c == '$';
    };
    if (label.name.size() > 64 || !letter(label.name.front()) ||
        !std::all_of(label.name.begin() + 1, label.name.end(), [&](char c) {
          return letter(c) || (c >= '0' && c <= '9') || c == '.';
        }))
      return invalid(label.origin, "invalid Db2 for z/OS ICSF key label identifier");
  }
  if (auto error = checkVolumes(options.volumes, 133)) return error;
  if (auto error = checkVolumes(options.removeVolumes, 59)) return error;
  if (auto error = checkVolumes(options.addVolumes, 59)) return error;

  auto next = found != groups_.end() && found->second ? *found->second : StorageGroup{};
  if (create) next.volumesKnown = !options.volumes.empty();
  for (const auto &volume : options.removeVolumes) {
    auto entry = next.volumes.find(volume.name);
    if (entry == next.volumes.end()) {
      if (next.volumesKnown)
        return invalid(volume.origin, "Db2 for z/OS storage group has no such volume in this script: " + volume.name);
    } else if (--entry->second == 0) {
      next.volumes.erase(entry);
    }
  }
  const auto &added = create ? options.volumes : options.addVolumes;
  for (const auto &volume : added) {
    if (!next.volumes.empty() && (next.volumes.count("*") != 0) != (volume.name == "*"))
      return invalid(volume.origin, "cannot mix named Db2 for z/OS volumes with SMS asterisks");
    auto &count = next.volumes[volume.name];
    if (count && volume.name != "*")
      return invalid(volume.origin, "Db2 for z/OS volume already assigned to this storage group: " + volume.name);
    ++count;
  }
  const auto count = std::accumulate(next.volumes.begin(), next.volumes.end(), std::size_t{0},
                                     [](auto n, const auto &entry) { return n + entry.second; });
  if (count > 133)
    return invalid(name.origin, "a Db2 for z/OS storage group can have up to 133 volume identifiers");
  groups_.insert_or_assign(name.name, std::move(next));
  return {};
}

} // namespace navidog::sql::compiler
