#include "frontends.hpp"
#include <charconv>
#include <limits>

namespace navidog::sql::compiler {

Db2zSpaceValue<std::uint64_t> Db2zParser::spaceNumber() {
  const auto range = current().range;
  return {ddlUnsignedInteger(), range};
}

Db2zSpaceValue<std::int64_t> Db2zParser::spaceSignedNumber() {
  const auto begin = current().range.begin;
  const bool negative = eat("-");
  const auto magnitude = ddlUnsignedInteger();
  if (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    fail("Db2 for z/OS table space number is out of range");
  const auto value = static_cast<std::int64_t>(magnitude);
  return {negative ? -value : value, {begin, previous().range.end}};
}

Db2zSpaceValue<bool> Db2zParser::spaceYesNo() {
  const auto origin = current().range;
  if (eat("YES")) return {true, origin};
  expect("NO");
  return {false, origin};
}

bool Db2zParser::spaceTuningOption(Db2zSpaceTuning &tuning, bool alter) {
  const auto unique = [&](const auto &slot, std::string_view keyword) {
    if (slot) fail("duplicate Db2 for z/OS table space option " + std::string(keyword));
  };
  if (eat("USING")) {
    unique(tuning.allocation, "USING");
    const bool db2 = eat("STOGROUP");
    if (!db2) expect("VCAT");
    tuning.allocation = Db2zSpaceAllocation{db2 ? Db2zStorageOwner::Db2 : Db2zStorageOwner::User, storageName()};
  } else if (eat("PRIQTY")) {
    unique(tuning.primaryKilobytes, "PRIQTY");
    tuning.primaryKilobytes = spaceSignedNumber();
  } else if (eat("SECQTY")) {
    unique(tuning.secondaryKilobytes, "SECQTY");
    tuning.secondaryKilobytes = spaceSignedNumber();
  } else if (eat("ERASE")) {
    unique(tuning.erase, "ERASE");
    tuning.erase = spaceYesNo();
  } else if (eat("DSSIZE")) {
    unique(tuning.dataSetGigabytes, "DSSIZE");
    if (current().kind == TokenKind::Db2zGigabytes) {
      const auto &token = current();
      const auto *end = token.value.data() + token.value.size() - 1;
      std::uint64_t number = 0;
      const auto result = std::from_chars(token.value.data(), end, number);
      if (result.ec != std::errc{} || result.ptr != end) fail("invalid Db2 for z/OS DSSIZE");
      tuning.dataSetGigabytes = Db2zSpaceValue<std::uint64_t>{number, take().range};
    } else {
      auto value = spaceNumber();
      expect("G");
      value.origin.end = previous().range.end;
      tuning.dataSetGigabytes = value;
    }
  } else if (eat("FREEPAGE")) {
    unique(tuning.freePage, "FREEPAGE");
    tuning.freePage = spaceNumber();
  } else if (eat("PCTFREE")) {
    if (tuning.freePercent || tuning.updateFreePercent) fail("duplicate Db2 for z/OS table space PCTFREE");
    if (!at("FOR")) tuning.freePercent = spaceNumber();
    if (at("FOR") && at("UPDATE", 1)) {
      take();
      take();
      tuning.updateFreePercent = spaceSignedNumber();
    } else if (!tuning.freePercent) {
      fail("Db2 for z/OS PCTFREE requires a percentage or FOR UPDATE");
    }
  } else if (eat("TRACKMOD")) {
    unique(tuning.trackMod, "TRACKMOD");
    tuning.trackMod = spaceYesNo();
  } else if (eat("COMPRESS")) {
    unique(tuning.compression, "COMPRESS");
    const auto option = spaceYesNo();
    auto compression = option.value ? Db2zCompression::Default : Db2zCompression::None;
    if (option.value && eat("FIXEDLENGTH")) compression = Db2zCompression::FixedLength;
    if (option.value && eat("HUFFMAN")) {
      if (compression != Db2zCompression::Default) fail("Db2 for z/OS COMPRESS allows one algorithm");
      compression = Db2zCompression::Huffman;
    }
    tuning.compression = Db2zSpaceValue<Db2zCompression>{compression, {option.origin.begin, previous().range.end}};
  } else if (eat("GBPCACHE")) {
    unique(tuning.groupCache, "GBPCACHE");
    const auto origin = current().range;
    auto cache = Db2zGroupCache::Changed;
    if (!eat("CHANGED")) {
      if (eat("ALL")) cache = Db2zGroupCache::All;
      else if (eat("SYSTEM")) cache = Db2zGroupCache::System;
      else if (eat("NONE")) cache = Db2zGroupCache::None;
      else fail("Db2 for z/OS GBPCACHE requires CHANGED, ALL, SYSTEM or NONE");
    }
    tuning.groupCache = Db2zSpaceValue<Db2zGroupCache>{cache, origin};
  } else {
    return false;
  }
  if (!alter && (tuning.primaryKilobytes || tuning.secondaryKilobytes || tuning.erase) &&
      (!tuning.allocation || tuning.allocation->owner != Db2zStorageOwner::Db2))
    fail("Db2 for z/OS CREATE TABLESPACE allocation quantities require USING STOGROUP");
  return true;
}

Db2zSpacePartition Db2zParser::spacePartition(bool alter) {
  syntaxNode();
  if (!eat("PARTITION")) expect("PART");
  Db2zSpacePartition result{spaceNumber(), {}};
  std::size_t options = 0;
  while (spaceTuningOption(result.tuning, alter)) ++options;
  if (alter && !options) fail("Db2 for z/OS ALTER PARTITION requires a table space option");
  if (alter && result.tuning.dataSetGigabytes && options > 1)
    fail("Db2 for z/OS ALTER PARTITION DSSIZE cannot be combined with other options");
  return result;
}

bool Db2zParser::tableSpaceOption(Db2zTableSpaceOptions &options, bool create) {
  const auto unique = [&](const auto &slot, std::string_view keyword) {
    if (slot) fail("duplicate Db2 for z/OS table space option " + std::string(keyword));
  };
  const auto begin = current().range.begin;
  if (create && eat("IN")) {
    unique(options.database, "IN");
    options.database = storageName();
  } else if (eat("BUFFERPOOL")) {
    unique(options.bufferPool, "BUFFERPOOL");
    options.bufferPool = storageName();
  } else if (create && eat("NUMPARTS")) {
    unique(options.initialPartitions, "NUMPARTS");
    options.initialPartitions = spaceNumber();
    if (eat("(")) {
      do options.partitions.push_back(spacePartition(false)); while (eat(","));
      expect(")");
    }
  } else if (eat("MAXPARTITIONS")) {
    unique(options.maxPartitions, "MAXPARTITIONS");
    options.maxPartitions = spaceNumber();
  } else if (eat("PAGENUM")) {
    unique(options.pageNumbering, "PAGENUM");
    const auto origin = current().range;
    if (create && eat("ABSOLUTE")) {
      options.pageNumbering = Db2zSpaceValue<Db2zPageNumbering>{Db2zPageNumbering::Absolute, origin};
    } else {
      expect("RELATIVE");
      options.pageNumbering = Db2zSpaceValue<Db2zPageNumbering>{Db2zPageNumbering::Relative, origin};
    }
  } else if (eat("SEGSIZE")) {
    unique(options.segmentPages, "SEGSIZE");
    options.segmentPages = spaceNumber();
  } else if (eat("MAXROWS")) {
    unique(options.maxRows, "MAXROWS");
    options.maxRows = spaceNumber();
  } else if (eat("CCSID")) {
    if (options.encoding || options.ccsid) fail("duplicate Db2 for z/OS table space CCSID");
    if (create) options.encoding = encodingScheme();
    else {
      const auto page = spaceNumber();
      options.ccsid = Db2zCodePage{page.value, page.origin};
    }
  } else if (eat("CLOSE")) {
    unique(options.close, "CLOSE");
    options.close = spaceYesNo();
  } else if (create && eat("DEFINE")) {
    unique(options.define, "DEFINE");
    options.define = spaceYesNo();
  } else if (at("LOG") || at("LOGGED") || (at("NOT") && at("LOGGED", 1))) {
    unique(options.logged, "LOGGED");
    if (eat("LOG")) options.logged = spaceYesNo();
    else {
      const bool logged = !eat("NOT");
      expect("LOGGED");
      options.logged = Db2zSpaceValue<bool>{logged, {begin, previous().range.end}};
    }
  } else if (eat("LOCKMAX")) {
    unique(options.lockMax, "LOCKMAX");
    if (eat("SYSTEM")) options.lockMax = Db2zSpaceValue<std::optional<std::uint64_t>>{{}, previous().range};
    else {
      const auto limit = spaceNumber();
      options.lockMax = Db2zSpaceValue<std::optional<std::uint64_t>>{limit.value, limit.origin};
    }
  } else if (eat("LOCKSIZE")) {
    unique(options.lockSize, "LOCKSIZE");
    const auto origin = current().range;
    auto size = Db2zLockSize::Any;
    if (!eat("ANY")) {
      if (eat("TABLESPACE")) size = Db2zLockSize::Space;
      else if (eat("PAGE")) size = Db2zLockSize::Page;
      else if (eat("ROW")) size = Db2zLockSize::Row;
      else if (eat("TABLE")) size = Db2zLockSize::Table;
      else fail("Db2 for z/OS LOCKSIZE requires ANY, TABLESPACE, PAGE or ROW");
    }
    options.lockSize = Db2zSpaceValue<Db2zLockSize>{size, origin};
  } else if (eat("LOCKPART")) {
    unique(options.lockPart, "LOCKPART");
    options.lockPart = spaceYesNo();
  } else if (eat("INSERT")) {
    unique(options.insertAlgorithm, "INSERT ALGORITHM");
    expect("ALGORITHM");
    options.insertAlgorithm = spaceNumber();
  } else if (eat("MEMBER")) {
    unique(options.memberCluster, "MEMBER CLUSTER");
    expect("CLUSTER");
    options.memberCluster = SourceRange{begin, previous().range.end};
  } else if (eat("FOR")) {
    unique(options.workUse, "FOR SORT/DGTT");
    const auto origin = current().range;
    const bool sort = eat("SORT");
    if (!sort) expect("DGTT");
    options.workUse = Db2zSpaceValue<Db2zWorkUse>{sort ? Db2zWorkUse::Sort : Db2zWorkUse::DeclaredTemporaryTable, origin};
  } else if (!create && eat("DROP")) {
    unique(options.dropPendingChanges, "DROP PENDING CHANGES");
    expect("PENDING");
    expect("CHANGES");
    options.dropPendingChanges = SourceRange{begin, previous().range.end};
  } else {
    return spaceTuningOption(options.tuning, !create);
  }
  return true;
}

void Db2zParser::tableSpaceCommand(Db2zStorageCommand &command, StatementKind kind) {
  Db2zTableSpaceOptions options;
  const bool create = kind == StatementKind::Create;
  command.name = storageName();
  if (!create && eat(".")) {
    options.database = std::move(command.name);
    command.name = storageName();
  }
  if (kind == StatementKind::Alter && (eat("ALTER") || at("PARTITION") || at("PART"))) {
    options.partitions.push_back(spacePartition(true));
  } else if (kind != StatementKind::Drop) {
    std::size_t count = 0;
    while (tableSpaceOption(options, create)) ++count;
    if (!create && count > 1 &&
        (options.dropPendingChanges || options.pageNumbering || options.segmentPages || options.tuning.dataSetGigabytes))
      fail("this Db2 for z/OS ALTER TABLESPACE option must appear alone");
    if (create)
      options.layout = options.initialPartitions && !options.maxPartitions ? Db2zSpaceLayout::Range : Db2zSpaceLayout::Growth;
  }
  if (options.workUse && context_.options.nativeProductVersion && context_.options.nativeProductVersion->major < 13)
    fail("Db2 for z/OS FOR SORT and FOR DGTT require Db2 13 function level 508", DiagnosticCode::UnsupportedVersion);
  command.options = std::move(options);
}

} // namespace navidog::sql::compiler
