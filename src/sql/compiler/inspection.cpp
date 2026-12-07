#include "frontends/frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <iterator>

namespace quesail::sql::compiler {
const char *inspectionKindName(InspectionKind kind) {
  switch (kind) {
  case InspectionKind::OceanBaseRecycleBin: return "RECYCLEBIN";
  case InspectionKind::TableGroups: return "TABLEGROUPS";
  case InspectionKind::DdlStatus: return "ADMIN SHOW DDL";
  case InspectionKind::DdlJobs: return "ADMIN SHOW DDL JOBS";
  case InspectionKind::Databases: return "DATABASES";
  case InspectionKind::Tables: return "TABLES";
  case InspectionKind::Columns: return "COLUMNS";
  case InspectionKind::Indexes: return "INDEX";
  case InspectionKind::TableStatus: return "TABLE STATUS";
  case InspectionKind::Variables: return "VARIABLES";
  case InspectionKind::Status: return "STATUS";
  case InspectionKind::ProcessList: return "PROCESSLIST";
  case InspectionKind::Warnings: return "WARNINGS";
  case InspectionKind::CnosDbQueries: return "QUERIES";
  case InspectionKind::ManticoreMeta: return "META";
  case InspectionKind::ManticoreVersion: return "VERSION";
  case InspectionKind::Errors: return "ERRORS";
  case InspectionKind::CreateDefinition: return "CREATE";
  case InspectionKind::Describe: return "DESCRIBE";
  case InspectionKind::Catalogs: return "CATALOGS";
  case InspectionKind::Schemas: return "SCHEMAS";
  case InspectionKind::Functions: return "FUNCTIONS";
  case InspectionKind::SessionProperties: return "SESSION";
  case InspectionKind::TableStatistics: return "STATS";
  case InspectionKind::Roles: return "ROLES";
  case InspectionKind::CurrentRoles: return "CURRENT ROLES";
  case InspectionKind::RoleGrants: return "ROLE GRANTS";
  case InspectionKind::Grants: return "GRANTS";
  case InspectionKind::ReplicaStatus: case InspectionKind::Replicas:
  case InspectionKind::BinaryLogStatus: case InspectionKind::BinaryLogs:
    return mysqlReplicationInspectionName(kind, false);
  }
  return "UNKNOWN";
}
const char *mysqlReplicationInspectionName(InspectionKind kind, bool legacy) {
  switch (kind) {
  case InspectionKind::ReplicaStatus: return legacy ? "SLAVE STATUS" : "REPLICA STATUS";
  case InspectionKind::Replicas: return legacy ? "SLAVE HOSTS" : "REPLICAS";
  case InspectionKind::BinaryLogStatus: return legacy ? "MASTER STATUS" : "BINARY LOG STATUS";
  case InspectionKind::BinaryLogs: return legacy ? "MASTER LOGS" : "BINARY LOGS";
  default: return nullptr;
  }
}
const char *inspectionObjectName(InspectionObject object) {
  switch (object) {
  case InspectionObject::Table: return "TABLE";
  case InspectionObject::View: return "VIEW";
  case InspectionObject::Database: return "DATABASE";
  case InspectionObject::Function: return "FUNCTION";
  case InspectionObject::Procedure: return "PROCEDURE";
  case InspectionObject::Trigger: return "TRIGGER";
  case InspectionObject::Event: return "EVENT";
  case InspectionObject::TableGroup: return "TABLEGROUP";
  case InspectionObject::Sequence: return "SEQUENCE";
  case InspectionObject::Schema: return "SCHEMA";
  case InspectionObject::MaterializedView: return "MATERIALIZED VIEW";
  }
  return "UNKNOWN";
}
Statement Parser::inspectionStatement() {
  fail("inspection statement is not implemented for this dialect",
       DiagnosticCode::UnsupportedSyntax);
}

std::string_view mySqlExplainFormatName(MySqlExplainFormat format) {
  switch (format) {
  case MySqlExplainFormat::Traditional: return "TRADITIONAL";
  case MySqlExplainFormat::Json: return "JSON";
  case MySqlExplainFormat::Tree: return "TREE";
  }
  return {};
}

bool Parser::mysqlExplainAhead() const {
  if (context_.dialect != Dialect::MySQL || context_.options.extension != SqlExtension::None ||
      (!at("EXPLAIN") && !at("DESC") && !at("DESCRIBE")))
    return false;
  return at("ANALYZE", 1) || at("FORMAT", 1) || at("INTO", 1) || at("FOR", 1) || at("WITH", 1) ||
         at("INSERT", 1) || at("REPLACE", 1) || at("UPDATE", 1) || at("DELETE", 1) ||
         queryAhead(1);
}

Statement Parser::mysqlExplain() {
  using Format = MySqlExplainFormat;
  Statement result;
  result.kind = StatementKind::Explain;
  auto &command = result.mysqlExplain.emplace();
  command.origin.begin = take().range.begin;
  if (at("ANALYZE")) {
    if (!context_.options.mySqlAtLeast(8, 0, 18))
      fail("MySQL EXPLAIN ANALYZE requires MySQL 8.0.18 or later", DiagnosticCode::UnsupportedVersion);
    take();
    command.analyze = true;
  }
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywordPunctuation = true;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("FORMAT")) {
    offer({"="});
    expect("=");
    if (!command.analyze) offer({"TRADITIONAL", "JSON", "TREE"});
    else if (context_.options.mySqlAtLeast(8, 3)) offer({"TREE", "JSON"});
    else offer({"TREE"});
    const Format formats[] = {Format::Traditional, Format::Json, Format::Tree};
    const auto spelling = asciiUpper(current().value);
    const auto format = std::find_if(std::begin(formats), std::end(formats), [&](Format candidate) {
      return (current().kind == TokenKind::Word || current().kind == TokenKind::String) &&
             spelling == mySqlExplainFormatName(candidate);
    });
    if (format == std::end(formats))
      fail("MySQL EXPLAIN FORMAT requires TRADITIONAL, JSON, or TREE");
    if (*format == Format::Tree && !context_.options.mySqlAtLeast(8, 0, 16))
      fail("MySQL EXPLAIN FORMAT TREE requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
    if (command.analyze && *format == Format::Traditional)
      fail("MySQL EXPLAIN ANALYZE does not allow TRADITIONAL output", DiagnosticCode::InvalidQueryShape);
    if (command.analyze && *format == Format::Json && !context_.options.mySqlAtLeast(8, 3))
      fail("MySQL EXPLAIN ANALYZE FORMAT JSON requires MySQL 8.3 or later and JSON format version 2",
           DiagnosticCode::UnsupportedVersion);
    command.format = *format;
    take();
  }
  if (at("INTO")) {
    if (command.analyze) fail("EXPLAIN ANALYZE does not accept INTO");
    if (!context_.options.mySqlAtLeast(8, 1))
      fail("MySQL EXPLAIN INTO requires MySQL 8.1 or later", DiagnosticCode::UnsupportedVersion);
    if (command.format != Format::Json)
      fail("EXPLAIN INTO requires an explicit FORMAT=JSON", DiagnosticCode::InvalidQueryShape);
    take();
    if (current().kind != TokenKind::Variable || current().value.rfind("@@", 0) == 0)
      fail("EXPLAIN INTO requires a MySQL user variable");
    command.intoVariable = take().value;
  }
  if (at("FOR")) {
    take();
    if (at("SCHEMA") || at("DATABASE")) {
      if (!context_.options.mySqlAtLeast(8, 2))
        fail("MySQL EXPLAIN FOR SCHEMA requires MySQL 8.2 or later", DiagnosticCode::UnsupportedVersion);
      take();
      if (completionNameAhead()) nameCompletionProbe_->mySqlExplainDatabase = true;
      const auto schema = namePart();
      command.schema = context_.ast.identifier(schema.identifier);
    } else if (context_.options.mySqlAtLeast(8, 2)) {
      if (command.analyze || command.intoVariable) offer({"SCHEMA", "DATABASE"});
      else offer({"SCHEMA", "DATABASE", "CONNECTION"});
    } else if (!command.analyze && !command.intoVariable) offer({"CONNECTION"});
    if (!command.schema) {
      if (command.analyze || command.intoVariable)
        fail("FOR CONNECTION cannot be combined with EXPLAIN ANALYZE or INTO", DiagnosticCode::InvalidQueryShape);
      expect("CONNECTION");
      command.connection = ddlUnsignedInteger();
    }
  }
  if (!command.connection) {
    offer({"SELECT", "TABLE", "VALUES", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"});
    if (completionNameAhead() && !command.schema) {
      auto &words = nameCompletionProbe_->keywords;
      if (command.analyze && !command.format) words.emplace_back("FORMAT");
      if (!command.analyze && !command.intoVariable) words.emplace_back("FOR CONNECTION");
      if (context_.options.mySqlAtLeast(8, 2)) words.emplace_back("FOR SCHEMA");
      if (!command.analyze && command.format == Format::Json && !command.intoVariable && context_.options.mySqlAtLeast(8, 1))
        words.emplace_back("INTO");
    }
    if (!queryAhead() && !at("WITH") && !at("INSERT") && !at("REPLACE") && !at("UPDATE") && !at("DELETE"))
      fail("expected a query or a supported write statement after MySQL EXPLAIN");
    auto explained = statement();
    if (explained.kind != StatementKind::Select && explained.kind != StatementKind::Insert &&
        explained.kind != StatementKind::Update && explained.kind != StatementKind::Delete)
      fail("expected a query or a supported write statement after MySQL EXPLAIN");
    result.source = storeQuery(std::move(explained));
  }
  command.origin.end = previous().range.end;
  return result;
}

Statement MySQLParser::inspectionStatement() {
  Statement s;
  s.kind = StatementKind::Inspect;
  s.inspection.emplace();
  auto &out = *s.inspection;
  auto pattern = [&] {
    if (current().kind != TokenKind::String)
      fail("inspection LIKE requires a string pattern");
    auto t = take();
    out.pattern = node({ExprKind::String, t.range, std::move(t.value), {}, {}});
  };
  auto target = [&](NameCompletionKind kind = NameCompletionKind::Relation) {
    out.target = referencedName(kind);
    if (out.target.size() > 2)
      fail("MySQL inspection names accept at most database.object");
  };
  if (eat("DESCRIBE") || eat("DESC") || eat("EXPLAIN")) {
    if (at("SELECT") || at("INSERT") || at("REPLACE") || at("UPDATE") ||
        at("DELETE") || at("WITH") || at("FORMAT") || at("ANALYZE") ||
        at("FOR") || at("TABLE") || at("VALUES") || at("("))
      fail("EXPLAIN query-plan form is not implemented in the local parser",
           DiagnosticCode::UnsupportedSyntax);
    out.kind = InspectionKind::Describe;
    target();
    noteTableColumn(out.target);
    if (current().kind == TokenKind::String)
      pattern();
    else if (nameToken())
      out.column = namePart();
    return s;
  }
  expect("SHOW");
  if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
      (at("COUNT") || at("WARNINGS") || at("ERRORS"))) {
    auto &diagnostics = out.diagnosticOptions.emplace();
    if (eat("COUNT")) {
      expect("(");
      expect("*");
      expect(")");
      diagnostics.countOnly = true;
    }
    if (eat("WARNINGS")) out.kind = InspectionKind::Warnings;
    else {
      expect("ERRORS");
      out.kind = InspectionKind::Errors;
    }
    if (eat("LIMIT")) {
      if (diagnostics.countOnly) fail("SHOW COUNT(*) diagnostics do not allow LIMIT");
      diagnostics.count = ddlUnsignedInteger();
      if (eat(",")) {
        diagnostics.offset = diagnostics.count;
        diagnostics.count = ddlUnsignedInteger();
      } else if (eat("OFFSET")) diagnostics.offset = ddlUnsignedInteger();
    }
    return s;
  }
  out.extended = eat("EXTENDED");
  out.full = eat("FULL");
  if (eat("GLOBAL")) out.scope = InspectionScope::Global;
  else if (eat("SESSION")) out.scope = InspectionScope::Session;
  bool filter = false, like = true, database = false;
  if (eat("DATABASES") || eat("SCHEMAS")) {
    out.kind = InspectionKind::Databases; filter = true;
  } else if (eat("TABLES")) {
    out.kind = InspectionKind::Tables; filter = database = true;
  } else if (eat("COLUMNS") || eat("FIELDS")) {
    out.kind = InspectionKind::Columns; filter = database = true;
    if (!eat("FROM") && !eat("IN")) fail("expected FROM or IN before table name");
    target();
  } else if (eat("INDEX") || eat("INDEXES") || eat("KEYS")) {
    out.kind = InspectionKind::Indexes; filter = database = true; like = false;
    if (!eat("FROM") && !eat("IN")) fail("expected FROM or IN before table name");
    target();
  } else if (eat("TABLE")) {
    expect("STATUS"); out.kind = InspectionKind::TableStatus; filter = database = true;
  } else if (eat("VARIABLES")) {
    out.kind = InspectionKind::Variables; filter = true;
  } else if (eat("STATUS")) {
    out.kind = InspectionKind::Status; filter = true;
  } else if (eat("PROCESSLIST")) {
    out.kind = InspectionKind::ProcessList;
  } else if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
             (at("REPLICA") || at("REPLICAS") || at("SLAVE") || at("MASTER") || at("BINARY"))) {
    const auto start = current().range.begin;
    out.legacyReplicationTerminology = at("SLAVE") || at("MASTER");
    if (eat("REPLICAS")) out.kind = InspectionKind::Replicas;
    else if (eat("REPLICA")) {
      expect("STATUS");
      out.kind = InspectionKind::ReplicaStatus;
    } else if (eat("SLAVE")) {
      if (eat("STATUS")) out.kind = InspectionKind::ReplicaStatus;
      else {
        expect("HOSTS");
        out.kind = InspectionKind::Replicas;
      }
    } else if (eat("MASTER")) {
      if (eat("STATUS")) out.kind = InspectionKind::BinaryLogStatus;
      else {
        expect("LOGS");
        out.kind = InspectionKind::BinaryLogs;
      }
    } else {
      expect("BINARY");
      if (eat("LOGS")) out.kind = InspectionKind::BinaryLogs;
      else {
        expect("LOG");
        expect("STATUS");
        out.kind = InspectionKind::BinaryLogStatus;
      }
    }
    const auto versionError = [&](const char *message) {
      if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::UnsupportedVersion, {start, previous().range.end}, message});
    };
    if (out.legacyReplicationTerminology && context_.options.mySqlVersion && context_.options.mySqlAtLeast(8, 4))
      versionError("MySQL 8.4 removed the legacy replication SHOW spelling");
    else if (!out.legacyReplicationTerminology) {
      if ((out.kind == InspectionKind::ReplicaStatus || out.kind == InspectionKind::Replicas) && !context_.options.mySqlAtLeast(8, 0, 22))
        versionError("SHOW REPLICA STATUS and SHOW REPLICAS require MySQL 8.0.22 or later");
      else if (out.kind == InspectionKind::BinaryLogStatus && !context_.options.mySqlAtLeast(8, 2))
        versionError("SHOW BINARY LOG STATUS requires MySQL 8.2 or later");
    }
    if (eat("FOR")) {
      if (out.kind != InspectionKind::ReplicaStatus) fail("FOR CHANNEL is only available for replica status");
      expect("CHANNEL");
      if (current().kind != TokenKind::String) fail("expected a quoted MySQL replication channel");
      out.replicationChannel = take().value;
    }
  } else if (eat("CREATE")) {
    out.kind = InspectionKind::CreateDefinition;
    if (eat("TABLE")) out.object = InspectionObject::Table;
    else if (eat("VIEW")) out.object = InspectionObject::View;
    else if (eat("DATABASE") || eat("SCHEMA")) out.object = InspectionObject::Database;
    else if (eat("FUNCTION")) out.object = InspectionObject::Function;
    else if (eat("PROCEDURE")) out.object = InspectionObject::Procedure;
    else if (eat("TRIGGER")) out.object = InspectionObject::Trigger;
    else if (eat("EVENT")) out.object = InspectionObject::Event;
    else if (context_.dialect == Dialect::MariaDB && eat("SEQUENCE")) {
      if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
        fail("SHOW CREATE SEQUENCE requires MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
      out.object = InspectionObject::Sequence;
    }
    else fail("this SHOW CREATE object is not implemented", DiagnosticCode::UnsupportedSyntax);
    if (out.object == InspectionObject::Database && eat("IF")) {
      expect("NOT"); expect("EXISTS"); out.ifNotExists = true;
    }
    if (context_.dialect == Dialect::TiDB &&
        (out.object == InspectionObject::Function || out.object == InspectionObject::Procedure ||
         out.object == InspectionObject::Trigger || out.object == InspectionObject::Event))
      fail("TiDB has no such stored object type", DiagnosticCode::UnsupportedSyntax);
    const auto kind = out.object == InspectionObject::View ? NameCompletionKind::View
        : out.object == InspectionObject::Function ? NameCompletionKind::FunctionObject
        : out.object == InspectionObject::Procedure ? NameCompletionKind::ProcedureObject
        : out.object == InspectionObject::Sequence ? NameCompletionKind::Sequence
        : out.object == InspectionObject::Table ? NameCompletionKind::Relation
        : NameCompletionKind::None;
    target(kind);
    if (out.object == InspectionObject::Database && out.target.size() != 1)
      fail("SHOW CREATE DATABASE requires one database name");
  } else {
    fail("this SHOW form is not implemented in the local parser",
         DiagnosticCode::UnsupportedSyntax);
  }
  if (out.full && out.kind != InspectionKind::Tables && out.kind != InspectionKind::Columns &&
      out.kind != InspectionKind::ProcessList)
    fail("FULL is only accepted for SHOW TABLES, COLUMNS and PROCESSLIST");
  if (out.extended && out.kind != InspectionKind::Tables && out.kind != InspectionKind::Columns &&
      out.kind != InspectionKind::Indexes)
    fail("EXTENDED is only accepted for SHOW TABLES, COLUMNS and INDEX");
  if (out.scope != InspectionScope::Default && out.kind != InspectionKind::Variables &&
      out.kind != InspectionKind::Status)
    fail("GLOBAL / SESSION is only accepted for SHOW VARIABLES and STATUS");
  if (database && (eat("FROM") || eat("IN")))
    out.database = namePart();
  // These are alternative spellings for the same database qualifier. Reject
  // contradictory qualifiers rather than silently choosing one.
  if (out.database && out.target.size() == 2 &&
      context_.ast.identifier(out.database->identifier) != context_.ast.identifier(out.target[0].identifier))
    fail("conflicting database qualifiers in SHOW statement");
  if (filter && like && eat("LIKE")) pattern();
  else if (filter && eat("WHERE")) s.where = expression();
  return s;
}

TableDefinition inspectionOutput(const ModelInspection &inspection,
                                 const NameResolutionContext &context,
                                 const LanguageOptions &options) {
  TableDefinition output;
  output.name = "__inspection_output";
  auto add = [&](std::string name, ValueType type = ValueType::String) {
    output.columns.push_back({std::move(name), type});
  };
  if (context.dialect == Dialect::Trino) {
    switch (inspection.kind) {
    case InspectionKind::Catalogs: add("Catalog"); break;
    case InspectionKind::Schemas: add("Schema"); break;
    case InspectionKind::Tables: add("Table"); break;
    case InspectionKind::Columns:
    case InspectionKind::Describe:
      add("Column"); add("Type"); add("Extra"); add("Comment");
      break;
    case InspectionKind::CreateDefinition:
      switch (inspection.object) {
      case InspectionObject::Table: add("Create Table"); break;
      case InspectionObject::Schema: add("Create Schema"); break;
      case InspectionObject::View: add("Create View"); break;
      case InspectionObject::MaterializedView: add("Create Materialized View"); break;
      case InspectionObject::Function: add("Create Function"); break;
      default: output.complete = output.arityKnown = false; break;
      }
      break;
    case InspectionKind::Functions:
      add("Function"); add("Return Type"); add("Argument Types"); add("Function Type");
      add("Deterministic", ValueType::Boolean); add("Description");
      break;
    case InspectionKind::SessionProperties:
      add("Name"); add("Value"); add("Default"); add("Type"); add("Description");
      break;
    case InspectionKind::TableStatistics:
      add("column_name");
      for (auto metric : {"data_size", "distinct_values_count", "nulls_fraction", "row_count"})
        add(metric, ValueType::Decimal);
      add("low_value"); add("high_value");
      break;
    case InspectionKind::Roles:
    case InspectionKind::CurrentRoles: add("Role"); break;
    case InspectionKind::RoleGrants: add("Role Grants"); break;
    case InspectionKind::Grants:
      for (auto column : {"Grantor", "Grantor Type", "Grantee", "Grantee Type", "Catalog", "Schema", "Table",
                          "Privilege", "Grantable", "With Hierarchy"}) add(column);
      break;
    default:
      output.complete = output.arityKnown = false;
    }
    return output;
  }
  if (context.dialect == Dialect::CnosDb) {
    switch (inspection.kind) {
    case InspectionKind::Tables: add("table_name"); break;
    case InspectionKind::Databases: add("database_name"); break;
    case InspectionKind::CnosDbQueries:
      add("query_id");
      for (auto name : {"query_type", "query_text", "user_name", "tenant_name", "database_name", "state"}) add(name);
      add("duration", ValueType::Decimal);
      break;
    case InspectionKind::Describe:
      if (inspection.object == InspectionObject::Database) {
        add("ttl"); add("shard", ValueType::Integer); add("vnode_duration");
        add("replica", ValueType::Integer); add("precision"); add("max_memcache_size");
        add("memcache_partitions", ValueType::Integer); add("wal_max_file_size");
        add("wal_sync", ValueType::Boolean); add("strict_write", ValueType::Boolean);
        add("max_cache_readers", ValueType::Integer);
      } else {
        add("column_name"); add("data_type"); add("column_type"); add("compression_codec");
      }
      break;
    default: output.complete = output.arityKnown = false; break;
    }
    return output;
  }
  switch (inspection.kind) {
  case InspectionKind::Databases: add("Database"); break;
  case InspectionKind::Tables: {
    if (options.extension == SqlExtension::ManticoreSearch) {
      add("Table");
      add("Type");
      break;
    }
    const auto database = inspection.database.value_or(context.database);
    if (!database.empty()) output.columns.push_back({"Tables_in_" + database, ValueType::String});
    else output.complete = output.arityKnown = false; // Dynamic result label is unknown.
    if (inspection.full) add("Table_type");
    break;
  }
  case InspectionKind::Columns:
  case InspectionKind::Describe:
    add("Field"); add("Type");
    if (inspection.full) add("Collation");
    add("Null"); add("Key"); add("Default"); add("Extra");
    if (inspection.full) { add("Privileges"); add("Comment"); }
    break;
  case InspectionKind::Indexes:
    add("Table"); add("Non_unique", ValueType::Integer); add("Key_name");
    add("Seq_in_index", ValueType::Integer); add("Column_name"); add("Collation");
    add("Cardinality", ValueType::Integer); add("Sub_part", ValueType::Integer);
    add("Packed"); add("Null"); add("Index_type"); add("Comment");
    add("Index_comment"); add("Visible"); add("Expression");
    break;
  case InspectionKind::TableStatus:
    for (auto name : {"Name", "Engine", "Version", "Row_format", "Rows", "Avg_row_length",
                      "Data_length", "Max_data_length", "Index_length", "Data_free", "Auto_increment",
                      "Create_time", "Update_time", "Check_time", "Collation", "Checksum", "Create_options", "Comment"})
      add(name, ValueType::Unknown); // Version/product-dependent scalar types.
    break;
  case InspectionKind::Variables:
  case InspectionKind::ManticoreMeta:
  case InspectionKind::Status: add("Variable_name"); add("Value"); break;
  case InspectionKind::ManticoreVersion: add("Component"); add("Version"); break;
  case InspectionKind::Warnings:
  case InspectionKind::Errors:
    if (inspection.diagnosticOptions && inspection.diagnosticOptions->countOnly)
      add(inspection.kind == InspectionKind::Warnings ? "@@session.warning_count" : "@@session.error_count", ValueType::Integer);
    else {
      add("Level");
      add("Code", ValueType::Integer);
      add("Message");
    }
    break;
  case InspectionKind::ProcessList:
    for (auto name : {"Id", "User", "Host", "db", "Command", "Time", "State", "Info"}) add(name, ValueType::Unknown);
    break;
  case InspectionKind::OceanBaseRecycleBin:
    add("OBJECT_NAME"); add("ORIGINAL_NAME"); add("TYPE"); add("CREATETIME", ValueType::Unknown);
    break;
  case InspectionKind::TableGroups:
    add("Tablegroup_name"); add("Table_name"); add("Database_name"); add("Sharding");
    break;
  case InspectionKind::DdlStatus:
    add("SCHEMA_VER", ValueType::Integer); add("OWNER_ID"); add("OWNER_ADDRESS");
    add("RUNNING_JOBS"); add("SELF_ID"); add("QUERY");
    break;
  case InspectionKind::DdlJobs:
    for (auto name : {"JOB_ID", "SCHEMA_ID", "TABLE_ID", "ROW_COUNT"}) add(name, ValueType::Integer);
    for (auto name : {"DB_NAME", "TABLE_NAME", "JOB_TYPE", "SCHEMA_STATE", "STATE", "COMMENTS"}) add(name);
    for (auto name : {"CREATE_TIME", "START_TIME", "END_TIME"}) add(name, ValueType::Unknown);
    output.complete = false; // Job output gains columns across versions.
    break;
  case InspectionKind::ReplicaStatus:
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::Replicas:
    add("Server_id", ValueType::Integer); add("Host"); add("Port", ValueType::Integer);
    if (!inspection.legacyReplicationTerminology) {
      add("Source_id", ValueType::Integer); add("Replica_UUID");
    } else output.complete = output.arityKnown = false;
    break;
  case InspectionKind::BinaryLogStatus:
    add("File"); add("Position", ValueType::Integer); add("Binlog_Do_DB"); add("Binlog_Ignore_DB"); add("Executed_Gtid_Set");
    break;
  case InspectionKind::BinaryLogs:
    add("Log_name"); add("File_size", ValueType::Integer);
    if (options.mySqlVersion && options.mySqlAtLeast(8, 0, 14)) add("Encrypted");
    if (!options.mySqlVersion) output.complete = output.arityKnown = false;
    break;
  case InspectionKind::CreateDefinition:
    if (inspection.object == InspectionObject::Sequence) {
      add("Table");
      add("Create Table");
    }
    break;
  case InspectionKind::Catalogs: case InspectionKind::Schemas: case InspectionKind::Functions:
  case InspectionKind::SessionProperties: case InspectionKind::TableStatistics: case InspectionKind::Roles:
  case InspectionKind::CurrentRoles: case InspectionKind::RoleGrants: case InspectionKind::Grants:
  case InspectionKind::CnosDbQueries:
    output.complete = output.arityKnown = false;
    break;
  }
  return output;
}
} // namespace quesail::sql::compiler
