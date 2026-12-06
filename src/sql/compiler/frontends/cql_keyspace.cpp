#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <unordered_set>

namespace navidog::sql::compiler {
namespace {
bool latinLetter(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

std::optional<std::uint64_t> natural(std::string_view value) {
  std::uint64_t result = 0;
  const auto *end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return result;
}

std::optional<std::int64_t> tabletCount(std::string_view value) {
  if (!value.empty() && value.front() == '+') value.remove_prefix(1);
  std::int64_t result = 0;
  // The server reads a signed numeric prefix and treats nonpositive values as the default.
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
  return parsed.ec == std::errc{} ? std::optional<std::int64_t>{result} : std::nullopt;
}

std::optional<bool> boolean(std::string_view value) {
  const auto upper = asciiUpper(value);
  if (upper == "TRUE" || upper == "YES" || upper == "1") return true;
  if (upper == "FALSE" || upper == "NO" || upper == "0") return false;
  return {};
}

std::string_view shortStrategyName(std::string_view value) {
  constexpr std::string_view prefix = "org.apache.cassandra.locator.";
  if (value.substr(0, prefix.size()) == prefix) value.remove_prefix(prefix.size());
  return value;
}

bool replicationFactor(std::string_view value, bool allowTransient) {
  const auto slash = value.find('/');
  const auto full = natural(value.substr(0, slash));
  if (!full || *full > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) return false;
  if (slash == std::string_view::npos) return true;
  const auto transient = natural(value.substr(slash + 1));
  return allowTransient && transient && *transient < *full;
}
} // namespace

NamePart CqlParser::keyspaceName(NameCompletionKind completion) {
  const auto qualified = referencedName(completion);
  if (qualified.size() != 1) fail("CQL keyspace names are not qualified");
  const auto key = qualified.front();
  const auto &value = context_.ast.identifier(key.identifier);
  const auto limit = context_.options.extension == SqlExtension::ScyllaDb ? 192u : 48u;
  if (value.empty() || (!key.quoted && !latinLetter(value.front())) ||
      value.size() > limit || std::any_of(value.begin(), value.end(), [](char ch) {
        return !latinLetter(ch) && (ch < '0' || ch > '9') && ch != '_';
      })) {
    if (!key.quoted && !value.empty() && !latinLetter(value.front())) {
      context_.report(DiagnosticCode::ExpectedToken, key.range, "unquoted CQL keyspace name must start with a letter");
      throw ParseFailure{};
    }
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, key.range,
                                      "invalid CQL keyspace name for this database"});
  }
  return key;
}

std::optional<Statement> CqlParser::dialectStatement() {
  if ((at("CREATE") && (at("INDEX", 1) || (at("CUSTOM", 1) && at("INDEX", 2)))) ||
      (at("DROP") && at("INDEX", 1))) return indexStatement();
  if (eat("USE")) {
    Statement statement;
    statement.kind = StatementKind::UseSchema;
    statement.useSchema = keyspaceName(NameCompletionKind::Schema);
    return statement;
  }
  if (!at("KEYSPACE", 1) || (!at("CREATE") && !at("ALTER") && !at("DROP"))) return {};
  Statement statement;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Schema;
  const auto begin = current().range.begin;
  if (eat("CREATE")) statement.kind = StatementKind::Create;
  else if (eat("ALTER")) statement.kind = StatementKind::Alter;
  else {
    expect("DROP");
    statement.kind = StatementKind::Drop;
  }
  expect("KEYSPACE");
  const bool create = statement.kind == StatementKind::Create;
  if (create) ifNotExists(ddl);
  else if (eat("IF")) {
    if (statement.kind == StatementKind::Alter && context_.options.extension == SqlExtension::ScyllaDb)
      fail("this ScyllaDB grammar does not support ALTER KEYSPACE IF EXISTS");
    expect("EXISTS");
    ddl.ifExists = true;
  }
  ddl.name.push_back(keyspaceName(create ? NameCompletionKind::None : NameCompletionKind::Schema));
  if (statement.kind == StatementKind::Drop) ddl.cqlKeyspace.emplace();
  else {
    const auto version = context_.options.nativeProductVersion;
    const bool defaultReplication = context_.options.extension == SqlExtension::ScyllaDb &&
        version && version->couldMeet(2026, 4);
    if (!create || !defaultReplication || at("WITH")) {
      expect("WITH");
      ddl.cqlKeyspace = keyspaceOptions(create && !defaultReplication);
    } else ddl.cqlKeyspace.emplace();
  }
  ddl.cqlKeyspace->origin = {begin, previous().range.end};
  return statement;
}

Token CqlParser::keyspaceScalar() {
  const bool sign = at("+") || at("-");
  const auto prefix = sign ? std::optional<Token>{take()} : std::nullopt;
  if (current().kind != TokenKind::String && current().kind != TokenKind::Number && !at("TRUE") && !at("FALSE"))
    fail("CQL keyspace option requires a string, number or Boolean");
  if (sign && current().kind != TokenKind::Number) fail("a sign requires a numeric CQL property");
  auto value = take();
  if (prefix) {
    value.range.begin = prefix->range.begin;
    value.value = prefix->value + value.value;
  }
  return value;
}

std::vector<CqlOptionEntry> CqlParser::keyspaceProperties() {
  std::vector<CqlOptionEntry> result;
  std::unordered_set<std::string> seen;
  expect("{");
  if (eat("}")) return result;
  do {
    syntaxNode();
    if (current().kind != TokenKind::String) fail("CQL keyspace property-map keys must be string literals");
    const auto key = take();
    if (!seen.insert(key.value).second) fail("duplicate CQL property-map key: " + key.value);
    expect(":");
    const auto value = keyspaceScalar();
    result.push_back({key.value, value, {key.range.begin, value.range.end}});
  } while (eat(","));
  expect("}");
  return result;
}

CqlKeyspaceSpec CqlParser::keyspaceOptions(bool requireReplication) {
  CqlKeyspaceSpec spec;
  const bool scylla = context_.options.extension == SqlExtension::ScyllaDb;
  const auto version = context_.options.nativeProductVersion;
  const bool defaultReplication = scylla && version && version->couldMeet(2026, 4);
  const auto report = [&](SourceRange origin, std::string message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, std::move(message)});
  };
  do {
    const auto begin = current().range.begin;
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"REPLICATION", "DURABLE_WRITES"};
      if (scylla) nameCompletionProbe_->keywords.push_back("TABLETS");
    }
    if (eat("REPLICATION")) {
      if (spec.replication) fail("duplicate CQL REPLICATION option");
      expect("=");
      auto &policy = spec.replication.emplace();
      policy.options = keyspaceProperties();
      policy.origin = {begin, previous().range.end};
      for (const auto &property : policy.options) {
        if (property.name != "class") continue;
        if (property.value.kind != TokenKind::String || property.value.value.empty())
          report(property.origin, "CQL replication class must be a nonempty string");
        else policy.className = property.value.value;
      }
      if (!policy.className) {
        if (!defaultReplication) report(policy.origin, "CQL REPLICATION requires a case-sensitive 'class' entry");
        else policy.strategy = CqlReplicationStrategy::NetworkTopology;
      } else {
        const auto name = shortStrategyName(*policy.className);
        if (name == "SimpleStrategy") policy.strategy = CqlReplicationStrategy::Simple;
        else if (name == "NetworkTopologyStrategy") policy.strategy = CqlReplicationStrategy::NetworkTopology;
        else if (name == "LocalStrategy") {
          policy.strategy = CqlReplicationStrategy::Local;
          if (!scylla) report(policy.origin, "Cassandra reserves LocalStrategy for system keyspaces");
        } else {
          policy.strategy = CqlReplicationStrategy::Custom;
          const auto upper = asciiUpper(name);
          if (upper == "SIMPLESTRATEGY" || upper == "NETWORKTOPOLOGYSTRATEGY" || upper == "LOCALSTRATEGY")
            report(policy.origin, "CQL replication strategy class names are case-sensitive");
        }
      }
      bool hasFactor = false;
      for (const auto &property : policy.options) {
        if (property.name == "class") continue;
        hasFactor |= property.name == "replication_factor";
        if (policy.strategy == CqlReplicationStrategy::Simple && property.name != "replication_factor")
          report(property.origin, "SimpleStrategy only supports the replication_factor property");
        else if ((policy.strategy == CqlReplicationStrategy::Simple ||
                  policy.strategy == CqlReplicationStrategy::NetworkTopology) &&
                 !replicationFactor(property.value.value, !scylla))
          report(property.origin, "invalid CQL replication factor");
      }
      if (scylla && policy.strategy == CqlReplicationStrategy::Simple && !hasFactor)
        report(policy.origin, "ScyllaDB SimpleStrategy requires replication_factor");
    } else if (eat("DURABLE_WRITES")) {
      if (spec.durableWrites.has_value()) fail("duplicate CQL DURABLE_WRITES option");
      expect("=");
      const auto value = keyspaceScalar();
      spec.durableWrites = boolean(value.value);
      if (!spec.durableWrites) {
        // ScyllaDB 6.2 treats an unrecognized Boolean string as false.
        if (!scylla) report(value.range, "Cassandra DURABLE_WRITES requires a Boolean");
        spec.durableWrites = false;
      }
    } else if (scylla && eat("TABLETS")) {
      if (spec.tablets) fail("duplicate ScyllaDB TABLETS option");
      expect("=");
      auto &tablets = spec.tablets.emplace();
      const auto properties = keyspaceProperties();
      tablets.origin = {begin, previous().range.end};
      for (const auto &property : properties) {
        if (property.name == "initial") {
          tablets.initial = tabletCount(property.value.value);
          if (!tablets.initial) report(property.origin, "ScyllaDB initial tablet count must begin with a signed integer");
        } else if (property.name == "enabled") {
          tablets.enabled = boolean(property.value.value);
          if (!tablets.enabled) report(property.origin, "ScyllaDB TABLETS enabled requires a Boolean");
        } else report(property.origin, "unknown ScyllaDB TABLETS property: " + property.name);
      }
    } else fail("unknown CQL keyspace option");
  } while (eat("AND"));
  if (requireReplication && !spec.replication)
    report(previous().range, "CREATE KEYSPACE requires REPLICATION");
  if (spec.tablets && spec.tablets->enabled == true && spec.replication &&
      spec.replication->strategy == CqlReplicationStrategy::Simple)
    report(spec.tablets->origin, "ScyllaDB SimpleStrategy does not support tablets");
  return spec;
}

void CqlParser::validateDialectStatement(const Statement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Table) return;
  const auto &ddl = *statement.ddl;
  if (ddl.name.size() <= 2) return;
  if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
    analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, ddl.name[2].range,
                                    "CQL table names accept only a keyspace qualifier"});
}
} // namespace navidog::sql::compiler
