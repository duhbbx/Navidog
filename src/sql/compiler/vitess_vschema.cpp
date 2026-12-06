#include "vitess_vschema.hpp"
#include "frontends/frontends.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace navidog::sql::compiler {

QualifiedName VitessParser::vSchemaObject() {
  QualifiedName name{namePart()};
  if (eat(".")) name.push_back(namePart(true));
  return name;
}

void VitessParser::vindexOptions(VitessVSchemaSyntax &command) {
  if (eat("USING")) command.indexType = namePart();
  if (!eat("WITH")) return;
  do {
    syntaxNode();
    BasicVitessVindexParameter<NamePart, QualifiedName> parameter;
    parameter.origin.begin = current().range.begin;
    parameter.name = namePart(true);
    expect("=");
    if (current().kind == TokenKind::String) {
      parameter.kind = VitessVindexValueKind::String;
      parameter.literal = take().value;
    } else if (current().kind == TokenKind::Number &&
               current().value.find_first_not_of("0123456789") == std::string::npos) {
      parameter.kind = VitessVindexValueKind::Integer;
      parameter.literal = take().value;
    } else {
      parameter.identifier.push_back(namePart(true));
      if (eat(".")) parameter.identifier.push_back(namePart(true));
    }
    parameter.origin.end = previous().range.end;
    command.parameters.push_back(std::move(parameter));
  } while (eat(","));
}

Statement VitessParser::alterVSchema() {
  using Action = VitessVSchemaAction;
  auto command = std::make_shared<VitessVSchemaSyntax>();
  command->origin.begin = current().range.begin;
  expect("ALTER");
  expect("VSCHEMA");
  if (eat("ON")) {
    command->object = vSchemaObject();
    const bool add = eat("ADD");
    if (!add) expect("DROP");
    if (eat("VINDEX")) {
      command->action = add ? Action::AttachVindex : Action::DetachVindex;
      command->indexName = namePart();
      if (add) {
        std::vector<NamePart> columns;
        columnList(columns);
        for (const auto &column : columns) command->columns.emplace_back(column, column.range);
        vindexOptions(*command);
      }
    } else {
      expect("AUTO_INCREMENT");
      command->action = add ? Action::AddAutoIncrement : Action::DropAutoIncrement;
      if (add) {
        const auto column = namePart();
        command->columns.emplace_back(column, column.range);
        expect("USING");
        command->sequence = vSchemaObject();
      }
    }
  } else if (eat("CREATE")) {
    expect("VINDEX");
    command->action = Action::CreateVindex;
    command->object = vSchemaObject();
    vindexOptions(*command);
  } else {
    const bool add = eat("ADD");
    if (!add) expect("DROP");
    if (!add && eat("VINDEX")) {
      command->action = Action::DropVindex;
    } else if (eat("SEQUENCE")) {
      command->action = add ? Action::AddSequence : Action::DropSequence;
    } else {
      expect("TABLE");
      command->action = add ? Action::AddTable : Action::DropTable;
    }
    command->object = vSchemaObject();
  }
  if (current().kind != TokenKind::End && !at(";")) fail("unexpected clause in ALTER VSCHEMA");
  command->origin.end = previous().range.end;
  Statement result;
  result.kind = StatementKind::Alter;
  result.vitessVSchema = std::move(command);
  return result;
}

std::shared_ptr<const ModelVitessVSchema> lowerVitessVSchema(const Compilation &c, const VitessVSchemaSyntax &syntax) {
  auto command = std::make_shared<ModelVitessVSchema>();
  const auto name = [&](const NamePart &part) { return c.ast.identifier(part.identifier); };
  const auto qualify = [&](const QualifiedName &parts) {
    std::vector<std::string> result;
    for (const auto &part : parts) result.emplace_back(name(part));
    return result;
  };
  command->action = syntax.action;
  command->origin = syntax.origin;
  command->object = qualify(syntax.object);
  command->sequence = qualify(syntax.sequence);
  if (syntax.indexName) command->indexName = name(*syntax.indexName);
  if (syntax.indexType) command->indexType = name(*syntax.indexType);
  for (const auto &[column, origin] : syntax.columns) command->columns.emplace_back(name(column), origin);
  for (const auto &parameter : syntax.parameters)
    command->parameters.push_back({name(parameter.name), parameter.kind, qualify(parameter.identifier),
                                   parameter.literal, parameter.origin});
  return command;
}

VitessScriptVSchema::Vindex VitessScriptVSchema::definition(const ModelVitessVSchema &command) {
  Vindex result;
  result.type = command.indexType.value_or("");
  for (const auto &parameter : command.parameters) {
    const auto key = asciiUpper(parameter.name) == "OWNER" ? "owner" : parameter.name;
    auto values = parameter.kind == VitessVindexValueKind::Identifier ?
        parameter.identifier : std::vector<std::string>{parameter.literal};
    // Bare identifiers and integral options share one string representation in VSchema.
    auto kind = parameter.kind == VitessVindexValueKind::Integer ? VitessVindexValueKind::Identifier : parameter.kind;
    result.parameters[key] = {kind, std::move(values)};
  }
  return result;
}

bool VitessScriptVSchema::Vindex::ownedBy(std::string_view table) const {
  const auto owner = parameters.find("owner");
  return owner != parameters.end() && owner->second.first == VitessVindexValueKind::Identifier &&
         owner->second.second.size() == 1 && owner->second.second.front() == table;
}

std::optional<std::string> VitessScriptVSchema::invalidPrimary(const Vindex &vindex, std::string_view table) {
  constexpr std::string_view nonUnique[]{
      "lookup", "lookup_hash", "lookup_unicodeloosemd5_hash", "consistent_lookup", "lookup_cost"};
  constexpr std::string_view ownable[]{
      "lookup_unique", "lookup_hash_unique", "lookup_unicodeloosemd5_hash_unique", "consistent_lookup_unique"};
  if (std::find(std::begin(nonUnique), std::end(nonUnique), vindex.type) != std::end(nonUnique))
    return "a Vitess primary vindex must be unique";
  if (vindex.ownedBy(table) &&
      std::find(std::begin(ownable), std::end(ownable), vindex.type) != std::end(ownable))
    return "a Vitess primary vindex cannot be owned by its table";
  return {};
}

std::optional<Diagnostic> VitessScriptVSchema::checkSequence(const ModelStatement &query) const {
  const auto &source = query.tables.front();
  const auto &name = source.name;
  const auto &keyspaceName = name.size() == 2 ? name.front() :
      query.context.database.empty() ? query.context.schema : query.context.database;
  const auto keyspace = keyspaces_.find(keyspaceName);
  if (keyspace == keyspaces_.end()) return {};
  const auto table = keyspace->second.tables.find(name.back());
  if (table == keyspace->second.tables.end()) return {};
  if (!table->second)
    return Diagnostic{DiagnosticCode::UnknownTable, source.sourceNameOrigin,
                      "Vitess sequence was removed from VSchema earlier: " + name.back()};
  if (table->second->type == TableType::Table)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, source.sourceNameOrigin,
                      "Vitess SELECT NEXT requires a sequence table: " + name.back()};
  return {};
}

std::optional<Diagnostic> VitessScriptVSchema::observe(const ModelStatement &query,
                                                       const CatalogSnapshot &catalog) {
  using Action = VitessVSchemaAction;
  const auto &command = *query.vitessVSchema;
  const auto action = command.action;
  const auto error = [&](std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, command.origin, std::move(message)};
  };
  const auto &object = command.object.back();
  const auto &keyspaceName = command.object.size() == 2 ? command.object.front() :
      query.context.database.empty() ? query.context.schema : query.context.database;
  if (action == Action::CreateVindex && !command.indexType)
    return error("CREATE VINDEX requires a Vitess vindex type");
  if (!command.columns.empty()) {
    if (const auto table = catalog.findTable(query.context, command.object); table && table->complete) {
      std::unordered_set<std::string> fields;
      fields.reserve(table->columns.size());
      for (const auto &field : table->columns) fields.insert(asciiUpper(field.name));
      for (const auto &[column, origin] : command.columns)
        if (!fields.count(asciiUpper(column)))
          return Diagnostic{DiagnosticCode::UnknownColumn, origin, "Vitess routing column not found: " + column};
    }
  }

  // With no selected keyspace, VTGate can route according to the topology.
  if (keyspaceName.empty()) return {};
  auto &keyspace = keyspaces_[keyspaceName];
  const auto knownTable = keyspace.tables.find(object);
  const auto *table = knownTable != keyspace.tables.end() && knownTable->second ? &*knownTable->second : nullptr;
  const bool tableDropped = knownTable != keyspace.tables.end() && !knownTable->second;
  const auto &indexName = command.indexName ? *command.indexName : object;
  const auto knownIndex = keyspace.vindexes.find(indexName);
  const auto *vindex = knownIndex != keyspace.vindexes.end() && knownIndex->second ? &*knownIndex->second : nullptr;

  const auto checkShardTransition = [&](std::string_view newMapping) -> std::optional<Diagnostic> {
    if (keyspace.sharded) return {};
    for (const auto &[name, entry] : keyspace.tables) {
      if (!entry) continue;
      if (entry->type == TableType::Sequence)
        return error("Vitess sequence must remain in an unsharded keyspace: " + name);
      if (entry->type == TableType::Table && name != newMapping && entry->mappings.empty())
        return error("Vitess sharding requires a primary vindex for table " + name);
    }
    return {};
  };

  switch (action) {
  case Action::CreateVindex:
    if (vindex) return error("Vitess vindex already exists: " + indexName);
    if (auto diagnostic = checkShardTransition({})) return diagnostic;
    keyspace.vindexes[indexName] = definition(command);
    keyspace.sharded = true;
    return {};
  case Action::DropVindex:
    if (knownIndex != keyspace.vindexes.end() && !vindex)
      return error("Vitess vindex was dropped earlier: " + indexName);
    for (const auto &[name, entry] : keyspace.tables)
      if (entry && std::find(entry->mappings.begin(), entry->mappings.end(), indexName) != entry->mappings.end())
        return error("Vitess vindex is still attached to table " + name);
    keyspace.vindexes[indexName].reset();
    return {};
  case Action::AddSequence:
  case Action::AddTable: {
    if (keyspace.sharded) return error("Vitess table or sequence registration requires an unsharded keyspace");
    if (table) return error("Vitess VSchema already contains " + object);
    auto &added = keyspace.tables[object].emplace();
    added.type = action == Action::AddSequence ? TableType::Sequence : TableType::Table;
    added.completeMappings = true;
    added.autoIncrement = false;
    return {};
  }
  case Action::DropSequence:
  case Action::DropTable:
    if (action == Action::DropSequence && keyspace.sharded)
      return error("Vitess sequence removal requires an unsharded keyspace");
    if (tableDropped) return error("Vitess VSchema already removed " + object);
    keyspace.tables[object].reset();
    return {};
  case Action::AttachVindex: {
    std::optional<Vindex> specified;
    if (command.indexType) specified = definition(command);
    if (!specified && knownIndex != keyspace.vindexes.end() && !vindex)
      return error("Vitess vindex was dropped earlier: " + indexName);
    if (specified && vindex && !vindex->matches(*specified))
      return error("Vitess vindex type, owner or parameters differ from its earlier definition: " + indexName);
    if (table && std::find(table->mappings.begin(), table->mappings.end(), indexName) != table->mappings.end())
      return error("Vitess vindex is already attached to table " + object);
    const bool createsIndex = specified && !vindex;
    if (createsIndex)
      if (auto diagnostic = checkShardTransition(object)) return diagnostic;
    const bool firstKnown = tableDropped || (table && table->completeMappings && table->mappings.empty());
    const auto *effective = specified ? &*specified : vindex;
    if (firstKnown && effective && (!table || table->type != TableType::Sequence))
      if (auto message = invalidPrimary(*effective, object)) return error(std::move(*message));

    if (createsIndex) {
      keyspace.vindexes[indexName] = std::move(*specified);
      keyspace.sharded = true;
    }
    auto &entry = keyspace.tables[object];
    if (!entry) {
      auto &added = entry.emplace();
      added.completeMappings = tableDropped;
      if (tableDropped) added.autoIncrement = false;
    }
    entry->mappings.push_back(indexName);
    entry->detached.erase(indexName);
    return {};
  }
  case Action::DetachVindex: {
    if (tableDropped) return error("Vitess VSchema already removed " + object);
    auto &entry = keyspace.tables[object];
    if (!entry) entry.emplace();
    auto &mappings = entry->mappings;
    const auto mapping = std::find(mappings.begin(), mappings.end(), indexName);
    if (mapping == mappings.end() && (entry->completeMappings || entry->detached.count(indexName)))
      return error("Vitess vindex is not attached to table " + object);
    if (mapping != mappings.end()) {
      if (entry->completeMappings && mapping == mappings.begin() &&
          mappings.size() > 1 && entry->type != TableType::Sequence) {
        const auto successor = keyspace.vindexes.find(*std::next(mapping));
        if (successor != keyspace.vindexes.end() && successor->second)
          if (auto message = invalidPrimary(*successor->second, object)) return error(std::move(*message));
      }
      mappings.erase(mapping);
    }
    if (entry->completeMappings && mappings.empty()) entry.reset();
    else entry->detached.insert(indexName);
    return {};
  }
  case Action::AddAutoIncrement:
  case Action::DropAutoIncrement: {
    if (tableDropped) return error("Vitess VSchema already removed " + object);
    const bool add = action == Action::AddAutoIncrement;
    if (table && table->autoIncrement == add)
      return error(add ? "Vitess table already has an auto-increment mapping" :
                         "Vitess table has no auto-increment mapping");
    auto &entry = keyspace.tables[object];
    if (!entry) entry.emplace();
    entry->autoIncrement = add;
    return {};
  }
  }
  return {};
}

} // namespace navidog::sql::compiler
