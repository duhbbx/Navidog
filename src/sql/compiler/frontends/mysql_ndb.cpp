#include "frontends.hpp"
#include "../mysql_ndb.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
std::uint64_t MySqlNdbParser::storageParameter(bool size) {
  if (current().kind != TokenKind::Number && current().kind != TokenKind::Word)
    fail("expected an unsigned NDB storage parameter");
  const auto token = take();
  std::string_view spelling = token.value;
  auto digits = spelling.find_first_not_of("0123456789");
  if (digits == std::string_view::npos) digits = spelling.size();
  if (!digits) fail("expected an unsigned NDB storage parameter");
  auto unit = std::string(spelling.substr(digits));
  if (unit.empty() && size && current().range.begin == token.range.end &&
      current().kind == TokenKind::Word)
    unit = take().value;
  std::uint64_t multiplier = 1;
  if (!unit.empty()) {
    const auto suffix = asciiUpper(unit);
    if (!size || (suffix != "K" && suffix != "M" && suffix != "G"))
      fail("NDB storage sizes accept K, M or G suffixes");
    multiplier = suffix == "K" ? 1024 : suffix == "M" ? 1024 * 1024 : 1024ull * 1024 * 1024;
  }
  std::uint64_t value = 0;
  const auto end = spelling.data() + digits;
  const auto parsed = std::from_chars(spelling.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end ||
      value > std::numeric_limits<std::uint64_t>::max() / multiplier)
    fail("NDB storage parameter is out of range");
  return value * multiplier;
}

std::optional<Statement> MySqlNdbParser::dialectStatement() {
  using Object = MySqlNdbStorageObject;
  using Option = MySqlNdbStorageOption;
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  const bool group = at("LOGFILE", 1) && at("GROUP", 2);
  const bool space = at("TABLESPACE", 1);
  if ((!create && !alter && !drop) || (!group && !space)) return MySQLParser::dialectStatement();
  take();
  take();
  if (group) expect("GROUP");
  auto disk = std::make_shared<BasicMySqlNdbDiskCommand<NamePart>>();
  disk->object = group ? Object::LogfileGroup : Object::Tablespace;
  disk->operation = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  disk->name = namePart();
  disk->nameOrigin = disk->name.range;

  const auto string = [&] {
    if (current().kind != TokenKind::String) fail("an NDB storage file or comment requires a string literal");
    return take();
  };
  if (!drop) {
    disk->dropFile = alter && space && eat("DROP");
    if (!disk->dropFile) expect("ADD");
    expect(group ? "UNDOFILE" : "DATAFILE");
    const auto file = string();
    if (file.value.empty()) fail("an NDB storage file name must be nonempty");
    disk->file = file.value;
    disk->fileOrigin = file.range;
  }
  if (space && create) {
    expect("USE");
    expect("LOGFILE");
    expect("GROUP");
    disk->logfileGroup = namePart();
    disk->logfileGroupOrigin = disk->logfileGroup->range;
  }

  while (true) {
    const auto begin = current().range.begin;
    if (eat("ENGINE")) {
      if (disk->engine) fail("duplicate NDB storage ENGINE option");
      eat("=");
      const auto engine = namePart();
      disk->engine = context_.ast.identifier(engine.identifier);
      if (!mysqlNdbEngine(*disk->engine)) fail("NDB Disk Data requires ENGINE NDB or NDBCLUSTER");
      if (space && (drop || disk->dropFile) && context_.options.mySqlAtLeast(8, 4))
        fail("ENGINE is unavailable here on MySQL NDB 8.4", DiagnosticCode::UnsupportedVersion);
    } else if (!drop && eat("WAIT")) {
      if (disk->wait) fail("duplicate NDB storage WAIT option");
      disk->wait = true;
    } else if (create && eat("COMMENT")) {
      if (disk->comment) fail("duplicate NDB storage COMMENT option");
      eat("=");
      disk->comment = string().value;
    } else {
      constexpr std::array options{Option::InitialSize, Option::UndoBufferSize, Option::RedoBufferSize,
                                   Option::ExtentSize, Option::NodeGroup};
      const auto found = std::find_if(options.begin(), options.end(), [&](auto option) {
        return at(mySqlNdbStorageOptionName(option));
      });
      if (found == options.end()) break;
      const auto option = *found;
      const bool allowed = !drop && !disk->dropFile &&
          (option == Option::InitialSize ||
           (create && (option == Option::NodeGroup ||
               (group && (option == Option::UndoBufferSize || option == Option::RedoBufferSize)) ||
               (space && option == Option::ExtentSize))));
      if (!allowed) fail("this NDB Disk Data operation does not accept the given size option");
      if (std::any_of(disk->parameters.begin(), disk->parameters.end(),
                      [option](const auto &parameter) { return parameter.kind == option; }))
        fail("duplicate NDB storage size option");
      take();
      eat("=");
      const auto value = storageParameter(option != Option::NodeGroup);
      disk->parameters.push_back({option, value, {begin, previous().range.end}});
    }
  }
  Statement result;
  result.kind = StatementKind::MySqlNdbStorage;
  result.mysqlNdbDisk = std::move(disk);
  return result;
}

MySqlNdbStorageSelection MySqlNdbParser::storageMedium(bool column) {
  const auto begin = current().range.begin;
  expect("STORAGE");
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"DISK", "MEMORY"};
    if (column) nameCompletionProbe_->keywords.emplace_back("DEFAULT");
  }
  auto medium = MySqlNdbStorageMedium::Default;
  if (eat("DISK")) medium = MySqlNdbStorageMedium::Disk;
  else if (eat("MEMORY")) medium = MySqlNdbStorageMedium::Memory;
  else if (!column || !eat("DEFAULT")) fail("expected DISK or MEMORY after STORAGE");
  return {medium, {begin, previous().range.end}};
}

bool MySqlNdbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!at("STORAGE")) return false;
  if (column.mysqlNdbStorage) fail("duplicate NDB column STORAGE option");
  column.mysqlNdbStorage = storageMedium(true);
  return true;
}

bool MySqlNdbParser::customTableOption(DdlSyntax &ddl) {
  if (!at("TABLESPACE") && !at("STORAGE")) return false;
  auto options = ddl.mysqlNdbStorage ? *ddl.mysqlNdbStorage : BasicMySqlNdbTableStorage<NamePart>{};
  if (eat("TABLESPACE")) {
    if (options.tablespace) fail("duplicate NDB table TABLESPACE option");
    eat("=");
    options.tablespace = namePart();
    options.tablespaceOrigin = options.tablespace->range;
  } else {
    if (options.storage) fail("duplicate NDB table STORAGE option");
    options.storage = storageMedium(false);
  }
  ddl.mysqlNdbStorage = std::make_shared<const BasicMySqlNdbTableStorage<NamePart>>(std::move(options));
  return true;
}

bool MySqlNdbParser::alterDialectTableOption(DdlSyntax &ddl) {
  return customTableOption(ddl) || mysqlEngineOrCommentOption(ddl);
}

void MySqlNdbParser::finishDialectStatement(Statement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Table ||
      !mysqlNdbEngine(statement.ddl->engine) ||
      (statement.kind != StatementKind::Create && statement.kind != StatementKind::Alter)) return;
  auto &ddl = *statement.ddl;
  const auto diagnose = [&](SourceRange origin, const char *message) {
    if (message && analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, message});
  };
  auto [table, problem] = readMySqlNdbTableOptions(ddl.tableComment, ddl.tableCommentOrigin,
      ddl.partition && ddl.partition->method != PartitionMethod::Key);
  ddl.mysqlNdbTable = std::move(table);
  diagnose(ddl.tableCommentOrigin, problem);
  const auto readColumn = [&](auto &column) {
    checkStop(context_);
    if (!column.comment || column.type.name.empty()) return;
    const auto type = context_.ast.identifier(column.type.name.back().identifier);
    auto [blob, error] = readMySqlNdbBlobOptions(*column.comment, column.commentOrigin, type);
    column.mysqlNdbBlob = std::move(blob);
    diagnose(column.commentOrigin, error);
  };
  for (auto &column : ddl.definitions) readColumn(column);
  for (auto &action : ddl.actions)
    if (action.column) readColumn(*action.column);
}
} // namespace quesail::sql::compiler
