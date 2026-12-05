#include "frontends.hpp"

namespace navidog::sql::compiler {

Db2zTableLocation Db2zParser::tableLocation() {
  Db2zTableLocation result{Db2zTableLocation::Kind::Unqualified, {}, {}, {previous().range.begin, 0}};
  if (eat("DATABASE")) {
    result.kind = Db2zTableLocation::Kind::Database;
    result.database = storageName();
  } else {
    auto target = storageName();
    if (eat(".")) {
      result.kind = Db2zTableLocation::Kind::TableSpace;
      result.database = std::move(target);
      result.target = storageName();
      if (at(".")) fail("Db2 for z/OS table space placement accepts only a database qualifier");
    } else {
      result.target = std::move(target);
    }
  }
  result.origin.end = previous().range.end;
  return result;
}

bool Db2zParser::customTableOption(DdlSyntax &ddl) {
  return ddl.object == ObjectKind::Table && db2zTableOption(ddl, true);
}

bool Db2zParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("IN")) fail("Db2 for z/OS ALTER TABLE cannot specify physical placement");
  if (!db2zTableOption(ddl, false)) return false;
  while (db2zTableOption(ddl, false)) {}
  if (at("IN")) fail("Db2 for z/OS ALTER TABLE cannot specify physical placement");
  return true;
}

bool Db2zParser::db2zTableOption(DdlSyntax &ddl, bool create) {
  const bool restrict = (create ? at("WITH") : at("ADD") || at("DROP")) && at("RESTRICT", 1);
  const bool logging = create && (at("LOGGED") || (at("NOT") && at("LOGGED", 1)));
  const bool volatileTable = at("VOLATILE") || (at("NOT") && at("VOLATILE", 1));
  if (!(restrict || logging || volatileTable || at("AUDIT") || at("DATA") || at("VALIDPROC") || at("APPEND") ||
        (create && (at("IN") || at("CCSID") || at("EDITPROC") || at("OBID"))))) return false;
  auto options = ddl.db2zTable ? std::make_shared<Db2zTableOptions>(*ddl.db2zTable)
                              : std::make_shared<Db2zTableOptions>();
  const auto unique = [&](const auto &slot, std::string_view keyword) {
    if (slot) fail("duplicate Db2 for z/OS table option " + std::string(keyword));
  };
  const auto begin = current().range.begin;
  if (restrict) {
    unique(options->restrictOnDrop, "RESTRICT ON DROP");
    const bool enable = !at("DROP");
    take();
    expect("RESTRICT");
    expect("ON");
    expect("DROP");
    options->restrictOnDrop = Db2zSpaceValue<bool>{enable, {begin, previous().range.end}};
  } else if (logging) {
    unique(options->logged, "LOGGED");
    const bool enable = !eat("NOT");
    expect("LOGGED");
    options->logged = Db2zSpaceValue<bool>{enable, {begin, previous().range.end}};
  } else if (volatileTable) {
    unique(options->volatileTable, "VOLATILE");
    const bool enable = !eat("NOT");
    expect("VOLATILE");
    eat("CARDINALITY");
    options->volatileTable = Db2zSpaceValue<bool>{enable, {begin, previous().range.end}};
  } else if (eat("IN")) {
    unique(options->location, "IN");
    options->location = tableLocation();
  } else if (eat("CCSID")) {
    unique(options->encoding, "CCSID");
    options->encoding = encodingScheme();
  } else if (eat("AUDIT")) {
    unique(options->audit, "AUDIT");
    const auto origin = current().range;
    auto audit = Db2zTableAudit::None;
    if (!eat("NONE")) {
      if (eat("ALL")) audit = Db2zTableAudit::All;
      else {
        expect("CHANGES");
        audit = Db2zTableAudit::Changes;
      }
    }
    options->audit = Db2zSpaceValue<Db2zTableAudit>{audit, origin};
  } else if (eat("DATA")) {
    unique(options->dataCapture, "DATA CAPTURE");
    expect("CAPTURE");
    const auto origin = current().range;
    const bool capture = !eat("NONE");
    if (capture) expect("CHANGES");
    options->dataCapture = Db2zSpaceValue<bool>{capture, origin};
  } else if (eat("EDITPROC")) {
    unique(options->editProcedure, "EDITPROC");
    auto proc = Db2zEditProcedure{storageName(), {}};
    if (at("WITHOUT") || (at("WITH") && at("ROW", 1))) {
      const auto modifier = current().range.begin;
      const bool attributes = !eat("WITHOUT");
      if (attributes) expect("WITH");
      expect("ROW");
      expect("ATTRIBUTES");
      proc.rowAttributes = Db2zSpaceValue<bool>{attributes, {modifier, previous().range.end}};
    }
    options->editProcedure = std::move(proc);
  } else if (eat("VALIDPROC")) {
    unique(options->validationProcedure, "VALIDPROC");
    if (!create && eat("NULL")) options->validationProcedure = Db2zIdentifier{{}, previous().range};
    else options->validationProcedure = storageName();
  } else if (eat("OBID")) {
    unique(options->obid, "OBID");
    options->obid = spaceNumber();
  } else {
    expect("APPEND");
    unique(options->append, "APPEND");
    options->append = spaceYesNo();
  }
  ddl.db2zTable = std::move(options);
  return true;
}

} // namespace navidog::sql::compiler
