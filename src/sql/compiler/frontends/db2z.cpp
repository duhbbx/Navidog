#include "frontends.hpp"

namespace navidog::sql::compiler {

std::optional<Statement> Db2zParser::dialectStatement() {
  if (!(at("CREATE") || at("ALTER") || at("DROP")) ||
      !(at("DATABASE", 1) || at("STOGROUP", 1) || at("TABLESPACE", 1))) return {};
  Statement statement;
  statement.kind = at("CREATE") ? StatementKind::Create : at("DROP") ? StatementKind::Drop : StatementKind::Alter;
  const bool create = statement.kind == StatementKind::Create;
  const bool drop = statement.kind == StatementKind::Drop;
  const auto begin = take().range.begin;
  auto command = std::make_shared<Db2zStorageCommand>();
  if (eat("TABLESPACE")) {
    tableSpaceCommand(*command, statement.kind);
  } else {
    const bool database = eat("DATABASE");
    if (!database) expect("STOGROUP");
    command->name = storageName();
    if (database) command->options = drop ? Db2zDatabaseOptions{} : databaseOptions(create);
    else command->options = drop ? Db2zStorageGroupOptions{} : stogroupOptions(create);
  }
  if (current().kind != TokenKind::End && !at(";")) fail("unexpected clause in Db2 for z/OS storage DDL");
  command->origin = {begin, previous().range.end};

  statement.db2zStorage = std::move(command);
  return statement;
}

Db2zIdentifier Db2zParser::storageName() {
  const auto part = namePart();
  return {canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted), part.range};
}

Db2zEncodingClause Db2zParser::encodingScheme() {
  const auto origin = current().range;
  if (eat("ASCII")) return {Db2zEncoding::Ascii, origin};
  if (eat("EBCDIC")) return {Db2zEncoding::Ebcdic, origin};
  if (eat("UNICODE")) return {Db2zEncoding::Unicode, origin};
  fail("Db2 for z/OS CCSID requires ASCII, EBCDIC or UNICODE");
}

Db2zDatabaseOptions Db2zParser::databaseOptions(bool create) {
  Db2zDatabaseOptions options;
  const auto assign = [&](std::optional<Db2zIdentifier> &target, const char *clause) {
    if (target) fail(std::string("duplicate Db2 for z/OS ") + clause);
    target = storageName();
  };
  while (current().kind != TokenKind::End && !at(";")) {
    if (eat("BUFFERPOOL")) {
      assign(options.bufferPool, "BUFFERPOOL");
    } else if (eat("INDEXBP")) {
      assign(options.indexBufferPool, "INDEXBP");
    } else if (eat("STOGROUP")) {
      assign(options.storageGroup, "STOGROUP");
    } else if (eat("CCSID")) {
      if (options.encoding || options.ccsid) fail("duplicate Db2 for z/OS CCSID");
      if (create) {
        options.encoding = encodingScheme();
      } else {
        const auto begin = current().range.begin;
        const auto number = ddlUnsignedInteger();
        options.ccsid = Db2zCodePage{number, {begin, previous().range.end}};
      }
    } else if (create && at("AS")) {
      if (options.workFile) fail("duplicate Db2 for z/OS AS WORKFILE");
      const auto begin = take().range.begin;
      expect("WORKFILE");
      options.workFile = SourceRange{begin, previous().range.end};
      if (eat("FOR")) options.member = storageName();
    } else {
      fail("unexpected option in Db2 for z/OS database definition");
    }
  }
  return options;
}

std::vector<Db2zIdentifier> Db2zParser::storageVolumes() {
  std::vector<Db2zIdentifier> result;
  expect("(");
  do {
    syntaxNode();
    if (current().kind == TokenKind::String || at("*")) {
      auto volume = take();
      result.push_back({volume.kind == TokenKind::String ? std::move(volume.value) : "*", volume.range});
    } else {
      result.push_back(storageName());
    }
  } while (eat(","));
  expect(")");
  return result;
}

Db2zStorageGroupOptions Db2zParser::stogroupOptions(bool create) {
  Db2zStorageGroupOptions options;
  const auto assign = [&](std::optional<Db2zIdentifier> &target, const char *clause) {
    if (target) fail(std::string("duplicate Db2 for z/OS ") + clause);
    target = storageName();
  };
  const auto volumes = [&](std::vector<Db2zIdentifier> &target) {
    if (!target.empty()) fail("duplicate Db2 for z/OS VOLUMES clause");
    expect("VOLUMES");
    target = storageVolumes();
  };
  while (current().kind != TokenKind::End && !at(";")) {
    if (create && at("VOLUMES")) {
      volumes(options.volumes);
    } else if (create && eat("VCAT")) {
      assign(options.catalog, "VCAT");
    } else if (!create && eat("ADD")) {
      volumes(options.addVolumes);
    } else if (!create && eat("REMOVE")) {
      volumes(options.removeVolumes);
    } else if (eat("DATACLAS")) {
      assign(options.dataClass, "DATACLAS");
    } else if (eat("MGMTCLAS")) {
      assign(options.managementClass, "MGMTCLAS");
    } else if (eat("STORCLAS")) {
      assign(options.storageClass, "STORCLAS");
    } else if (at("NO") || at("KEY")) {
      if (options.keyLabel) fail("duplicate Db2 for z/OS KEY LABEL");
      const auto begin = current().range.begin;
      const bool remove = eat("NO");
      expect("KEY");
      expect("LABEL");
      options.keyLabel = remove ? Db2zIdentifier{{}, {begin, previous().range.end}} : storageName();
    } else {
      fail("unexpected option in Db2 for z/OS storage group definition");
    }
  }
  return options;
}

} // namespace navidog::sql::compiler
