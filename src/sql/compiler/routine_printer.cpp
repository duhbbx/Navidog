#include "conversion_internal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_local_scalar.hpp"
#include <utility>
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace quesail::sql::compiler {
namespace {
struct EmitFailure {
  Diagnostic diagnostic;
};
class RoutineEmitter {
  RoutineModel model;
  Dialect target;
  ConversionOptions options;
  GenerationOptions names;
  std::string output;
  int indent = 0;
  std::size_t emissionDepth = 0, emissionVisits = 0;
  std::set<std::uint32_t> emitting;
  std::set<std::uint32_t> labeledLoops, repeatLoops;
  std::map<ProceduralScopeId, std::uint32_t> numericLoopScopes;
  const RoutineAst &ast() const { return model.syntax; }
  DialectProfile targetProfile() const {
    return {target, options.targetLanguage ? options.targetLanguage->extension : SqlExtension::None};
  }
  bool mysql() const {
    return isMySqlDialect(target);
  }
  bool pg() const { return target == Dialect::PostgreSQL; }
  bool oracle() const { return target == Dialect::Oracle; }
  bool mssql() const { return target == Dialect::SQLServer; }
  bool firebird() const { return target == Dialect::Firebird; }
  [[noreturn]] void fail(SourceRange range, const std::string &message,
                         DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) {
    throw EmitFailure{{code, range, message}};
  }
  void append(const std::string &s) {
    if ((options.language.shouldStop && options.language.shouldStop()) ||
        (options.generation.shouldStop && options.generation.shouldStop()))
      throw EmitFailure{{DiagnosticCode::Stopped, ast().origin,
                         "routine generation cancelled"}};
    if (s.size() > options.generation.maxBytes - output.size())
      fail(ast().origin, "routine output limit exceeded");
    output += s;
  }
  void line(const std::string &s) {
    append(std::string(std::size_t(indent) * 2, ' ') + s + "\n");
  }
  void sqlServerThrow(const std::string &statement) {
    // In T-SQL the statement before THROW, including an IF ending in END, must be terminated.
    const auto previous = output.find_last_not_of(" \t\r\n");
    const bool needsSeparator = previous != std::string::npos && output[previous] != ';';
    line((needsSeparator ? ";" : "") + statement + ";");
  }
  std::string quote(const std::string &s) const {
    const char open = mysql()   ? '`'
                      : mssql() ? '['
                                : '"',
               close = mssql() ? ']' : open;
    std::string n(1, open);
    for (char c : s) {
      if (c == close)
        n += c;
      n += c;
    }
    return n + close;
  }
  std::string postgresMessageLiteral(const std::string &value) {
    std::string out = "E'";
    for (const auto ch : value) {
      if (ch == '\0') fail(ast().origin, "PostgreSQL strings cannot contain NUL");
      if (ch == '\'' || ch == '\\') out += ch;
      out += ch;
    }
    return out + "'";
  }
  std::string commentLiteral(const std::string &value) {
    const bool noBackslashEscapes = options.targetLanguage
        ? options.targetLanguage->mysqlNoBackslashEscapes : options.language.mysqlNoBackslashEscapes;
    std::string literal = "'";
    for (char ch : value) {
      if (ch == '\0') {
        if (noBackslashEscapes)
          fail(ast().origin, "routine COMMENT with NUL requires MySQL string escapes");
        literal += "\\0";
        continue;
      }
      if (ch == '\'' || (ch == '\\' && !noBackslashEscapes))
        literal += ch;
      literal += ch;
    }
    return literal + "'";
  }
  std::string loopLabel(std::uint32_t loop) const {
    return quote("nvd_loop_" + std::to_string(loop));
  }
  std::string loopPrefix(std::uint32_t loop) const {
    if (mssql() || !labeledLoops.count(loop)) return {};
    const auto label = loopLabel(loop);
    return mysql() ? label + ": " : "<<" + label + ">> ";
  }
  std::string qualified(const std::vector<std::string> &n) const {
    std::string result;
    for (const auto &p : n) {
      if (!result.empty())
        result += '.';
      result += quote(p);
    }
    return result;
  }
  std::string variable(ProceduralSymbolId id, bool qualifiedName = true) const {
    const auto &v = names.localNames.at(id);
    if (v.positional) return "$" + std::to_string(v.positional);
    if (mssql())
      return "@" + v.name;
    if (ast().damengTrigger && !v.name.empty() && v.name.front() == ':')
      return v.name;
    return qualifiedName && !v.scope.empty()
               ? quote(v.scope) + "." + quote(v.name)
               : quote(v.name);
  }
  std::map<ProceduralScopeId, std::string> oracleBlockLabels;
  std::string blockLabel(ProceduralScopeId scope) const {
    const auto existing = oracleBlockLabels.find(scope);
    if (existing != oracleBlockLabels.end()) return existing->second;
    return "nvd_b" + std::to_string(scope);
  }
  template<class Type>
  std::string scopedOracleType(const Type &type, bool qualifiedName) const {
    if (!qualifiedName) return quote(type.name);
    const auto *package = ast().oraclePackageBody ? &*ast().oraclePackageBody : nullptr;
    const auto label = package && package->scope == type.scope
        ? ast().name.back() : blockLabel(type.scope);
    return quote(label) + "." + quote(type.name);
  }
  std::string type(const BasicTypeSpec<std::vector<std::string>> &t, ProceduralSymbolId source = 0,
                   const std::vector<std::string> &sourceFields = {}, ProceduralCursorId cursor = 0) {
    if (mssql() && t.name == std::vector<std::string>{"CURSOR"}) return "CURSOR";
    if (t.anchor != TypeAnchor::None) {
      if (firebird() && ast().firebirdModule) {
        if (t.anchor != TypeAnchor::Type || t.name.size() != 2 || source)
          fail(t.origin, "invalid Firebird anchored type");
        return "TYPE OF COLUMN " + qualified(t.name);
      }
      if (ast().dialect == Dialect::MariaDB || target == Dialect::MariaDB) {
        if (ast().dialect != target)
          fail(t.origin, "MariaDB anchored types require their native lookup scope and row shape");
        const auto prefix = t.anchor == TypeAnchor::RowType ? "ROW TYPE OF " : "TYPE OF ";
        return prefix + (source ? variable(source) : qualified(t.name));
      }
      if (oracle() && !source && cursor && t.anchor == TypeAnchor::RowType)
        return scopedOracleType(ast().cursors.at(cursor), t.name.size() > 1) + "%ROWTYPE";
      std::string result = source ? variable(source, t.name.size() > 1 + sourceFields.size())
                                  : qualified(t.name);
      for (const auto &member : sourceFields) result += "." + quote(member);
      result += t.anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE";
      for (int i = 0; i < t.arrayDimensions; ++i) result += "[]";
      return result;
    }
    auto result = generateTypeSql(t, target);
    if (!result.ok())
      throw EmitFailure{result.diagnostics.front()};
    return result.sql;
  }
  std::string scalar(const ProceduralModelNode &node) {
    if (node.code.roots.empty())
      return {};
    if (node.postgresScalarQuery) return postgresSelectTail(node);
    const auto &q = node.code.queries.at(node.code.roots.front() - 1);
    if (q.projections.size() != 1)
      fail(node.syntax.origin, "expected scalar procedural expression");
    if (oracle())
      for (const auto &e : q.expressions)
        if (e.kind == ExprKind::Subquery)
          fail(e.origin, "Oracle PL/SQL scalar subqueries require explicit "
                         "SELECT INTO/cardinality handling");
    auto expression = generateExpression(
        node.code, q.id, q.projections.front().expression, targetProfile(), names);
    if (!expression.ok())
      throw EmitFailure{expression.diagnostics.front()};
    return expression.sql;
  }
  std::string assignmentDestination(const ProceduralAstNode &node) {
    if (node.oracleAssignmentTarget) {
      const auto &destination = model.nodes.at(node.oracleAssignmentTarget);
      if (!oracle() || targetProfile().extension != SqlExtension::None)
        fail(destination.syntax.origin, "collection assignment requires native Oracle PL/SQL");
      return scalar(destination);
    }
    if (node.kind == ProceduralKind::MySqlSessionAssignment) {
      if (!mysql() || !isCanonicalMySqlUserVariable(node.sessionVariable))
        fail(node.origin, "unsupported MySQL session variable spelling");
      return node.sessionVariable;
    }
    auto destination = variable(node.target, node.targetField.has_value());
    if (node.oracleCollectionIndex) {
      const auto &index = model.nodes.at(node.oracleCollectionIndex);
      if (!oracle() || targetProfile().extension != SqlExtension::None)
        fail(index.syntax.origin, "collection assignment requires native Oracle PL/SQL");
      destination += "(" + scalar(index) + ")";
    }
    if (node.targetField) destination += "." + quote(*node.targetField);
    for (const auto &field : node.targetFieldPath) destination += "." + quote(field);
    return destination;
  }
  std::string assignmentValue(const ProceduralModelNode &node) {
    if (!node.syntax.mariaDbAssignmentDefault) return scalar(node);
    if (target != Dialect::MariaDB || ast().dialect != target)
      fail(*node.syntax.mariaDbAssignmentDefault, "routine DEFAULT requires MariaDB runtime initialization semantics");
    return "DEFAULT";
  }
  std::string postgresSelectTail(const ProceduralModelNode &node) {
    auto generated = generateSql(node.code, targetProfile(), names);
    if (!generated.ok()) throw EmitFailure{generated.diagnostics.front()};
    const auto end = generated.sql.find_last_not_of(" \t\r\n");
    if (generated.sql.rfind("SELECT ", 0) != 0 || end == std::string::npos || generated.sql[end] != ';')
      fail(node.syntax.origin, "expected the SELECT tail of a PostgreSQL procedural expression");
    return generated.sql.substr(7, end - 7);
  }
  bool portableCaseScalar(const ProceduralModelNode &node) const {
    if (node.code.roots.empty())
      return false;
    const auto &q = node.code.queries.at(node.code.roots.front() - 1);
    const auto &expression = q.expressions.at(q.projections.at(0).expression);
    const auto &type = node.code.types.get(expression.sqlType);
    return expression.kind == ExprKind::Null ||
           exactSignedIntegerLiteral(q, q.projections.at(0).expression).has_value() ||
           (type.family == TypeFamily::Integer && !type.arrayDimensions &&
            !type.sqliteAffinity && type.opaqueName.empty() && type.bits &&
            *type.bits <= 64 && type.unsignedInteger == false);
  }
  void validateCase(const ProceduralModelNode &node) {
    const auto &syntax = node.syntax;
    if (mssql())
      fail(syntax.origin, "T-SQL CASE statements require a control-flow rewrite");
    if (target == ast().dialect)
      return;
    if (!syntax.hasElse)
      fail(syntax.origin, "unmatched CASE raises a dialect-specific exception; supply an explicit ELSE for conversion");
    if (node.code.empty())
      return;
    if (!portableCaseScalar(node))
      fail(syntax.origin, "simple CASE conversion requires a signed integer or NULL selector with portable equality");
    for (auto branchId : syntax.children) {
      const auto &branch = model.nodes.at(branchId).syntax;
      if (branch.caseOperands.size() > 1 && !pg())
        fail(branch.origin, "multiple WHEN values require preserving evaluation order in the target");
      for (auto value : branch.caseOperands)
        if (!portableCaseScalar(model.nodes.at(value)))
          fail(model.nodes.at(value).syntax.origin, "simple CASE conversion requires signed integer or NULL WHEN values");
    }
  }
  void lowerSelectInto(ProceduralModelNode &node) {
    if (node.code.empty() || target == ast().dialect) return;
    const bool sourceMySql = isMySqlDialect(ast().dialect);
    auto &q = node.code.queries.at(node.code.roots.at(0) - 1);
    if (q.mysqlSelectInto) {
      const auto &into = *q.mysqlSelectInto;
      if (q.setOperation || q.valuesQuery || q.tableQuery != TableQuerySyntax::None ||
          !q.rowLocks.empty() || into.targets.size() != q.projections.size() ||
          std::any_of(into.targets.begin(), into.targets.end(),
                      [](const auto &destination) { return destination.userVariable; }))
        fail(into.origin, "SELECT INTO requires preserving MySQL variable scope and row-count behavior");
      SelectIntoAssignment assignment;
      assignment.mode = SelectIntoMode::SingleRowOrUnchanged;
      assignment.origin = into.origin;
      for (const auto &destination : into.targets)
        assignment.targets.push_back(destination.localSymbol);
      q.selectInto = std::move(assignment);
      q.mysqlSelectInto.reset();
    }
    if (!q.selectInto || (sourceMySql && mysql())) return;
    if (q.selectInto->recordTarget || !q.selectInto->fields.empty())
      fail(node.syntax.origin, "record SELECT INTO requires an explicit target record mapping");
    if (!(sourceMySql && pg()) && !(ast().dialect == Dialect::PostgreSQL && mysql()))
      fail(node.syntax.origin, "SELECT INTO target requires an explicit assignment and row-count policy");
    if (!q.tables.empty() || !q.ctes.empty() || q.where || q.having || !q.groupBy.empty() ||
        !q.orderBy.empty() || q.limit || q.offset)
      fail(node.syntax.origin, "SELECT INTO conversion needs an exactly-one-row proof; empty and multiple rows behave differently");
    for (std::size_t i = 0; i < q.projections.size(); ++i) {
      const auto id = q.projections[i].expression;
      const auto &value = q.expressions.at(id);
      const auto &symbol = ast().symbols.at(q.selectInto->targets.at(i));
      const auto destination = resolveDeclaredType(symbol.type, target, TypeUse::Declaration).type;
      if (destination.family != TypeFamily::Integer || !destination.bits || *destination.bits > 64 ||
          destination.unsignedInteger != false || destination.arrayDimensions)
        fail(symbol.origin, "SELECT INTO conversion requires an exact signed integer destination");
      if (value.kind == ExprKind::Null) continue;
      if (const auto number = exactSignedIntegerLiteral(q, id)) {
        const auto bits = *destination.bits;
        if (bits == 64 || (*number >= -(std::int64_t{1} << (bits - 1)) &&
                           *number < (std::int64_t{1} << (bits - 1)))) continue;
      }
      const auto &type = node.code.types.get(value.sqlType);
      if (value.localSymbol && type.family == TypeFamily::Integer && type.bits &&
          *type.bits <= *destination.bits && type.unsignedInteger == false && !type.arrayDimensions) continue;
      fail(value.origin, "SELECT INTO value needs a lossless source and target assignment type");
    }
    q.selectInto->mode = pg() ? SelectIntoMode::ExactlyOne : SelectIntoMode::SingleRowOrUnchanged;
  }
  void validateAndLower() {
    if (ast().firebirdModule || firebird()) {
      if (!ast().firebirdModule || !firebird() || !options.qualifiers.empty())
        fail(ast().origin, "Firebird PSQL requires its own procedural and deployment semantics");
      names = options.generation;
      names.compactExpressions = true;
      names.localNames.assign(ast().symbols.size(), {});
      for (const auto &symbol : ast().symbols) names.localNames.at(symbol.id).name = symbol.name;
      return;
    }
    if (ast().mysqlEvent && (target != ast().dialect || !options.qualifiers.empty()))
      fail(ast().origin, "scheduled events require an explicit target scheduling and schema policy");
    if (const auto &trigger = ast().mySqlTrigger) {
      if (target != ast().dialect || targetProfile().extension != SqlExtension::None || !options.qualifiers.empty())
        fail(trigger->header.targetOrigin, "triggers require the source row, ordering, and schema semantics");
      if (target == Dialect::MySQL && trigger->header.ifGuard &&
          !options.targetLanguage.value_or(options.language).mySqlAtLeast(8, 0, 29))
        fail(ast().origin, "target CREATE TRIGGER IF NOT EXISTS requires MySQL 8.0.29",
             DiagnosticCode::UnsupportedVersion);
      const auto language = options.targetLanguage.value_or(options.language);
      if (!trigger->header.additionalEvents.empty() && !language.mariaDbAtLeast(12))
        fail(ast().origin, "target trigger event lists require MariaDB 12.0", DiagnosticCode::UnsupportedVersion);
      if (!trigger->header.updateColumns.empty() && !language.mariaDbAtLeast(11, 8))
        fail(ast().origin, "target trigger update columns require MariaDB 11.8", DiagnosticCode::UnsupportedVersion);
      if (target == Dialect::MariaDB && !language.mariaDbAtLeast(12))
        for (const auto &step : model.nodes)
          for (const auto &query : step.code.queries)
            for (std::size_t id = 1; id < query.expressions.size(); ++id)
              if (const auto &expression = query.expressions.at(id);
                  expression.kind == ExprKind::MariaDbTriggerPredicate)
                fail(step.syntax.origin, "target trigger event predicates require MariaDB 12.0", DiagnosticCode::UnsupportedVersion);
    }
    if (target == Dialect::TiDB)
      fail(ast().origin, "TiDB does not support stored procedures or stored functions");
    if (target == Dialect::SQLite)
      fail(ast().origin,
           "SQLite has no stored SQL function/procedure language equivalent");
    if (ast().anonymousBlock && target != ast().dialect)
      fail(ast().origin, "an anonymous block requires the source dialect's procedural semantics");
    if (ast().oraclePackageBody && (!oracle() || !options.qualifiers.empty()))
      fail(ast().origin, "Oracle package bodies require the original package and schema scope");
    if (ast().damengTrigger && (!oracle() || targetProfile().extension != SqlExtension::Dameng ||
                               !options.qualifiers.empty()))
      fail(ast().damengTrigger->relationOrigin, "Dameng triggers require the source row and schema semantics");
    if (const auto &macro = ast().oracleSqlMacro) {
      const auto language = options.targetLanguage.value_or(options.language);
      if (!oracle() || target != ast().dialect || !options.qualifiers.empty() ||
          featureStatus(target, language, SqlFeature::OracleTableMacro) == FeatureStatus::Unavailable)
        fail(macro->origin, "Oracle SQL macros require the original dialect and schema resolution of their returned SQL");
      if (featureStatus(target, language, SqlFeature::OracleTableMacro) == FeatureStatus::RequiresNewerVersion ||
          (macro->explicitKind && featureStatus(target, language, SqlFeature::OracleExplicitMacroKind) != FeatureStatus::Available))
        fail(macro->origin, "target Oracle version does not support this SQL_MACRO declaration",
             DiagnosticCode::UnsupportedVersion);
    }
    if (ast().name.empty() && !ast().anonymousBlock)
      fail(ast().origin, "routine name is missing");
    if (ast().damengEncryption && targetProfile().extension != SqlExtension::Dameng)
      fail(*ast().damengEncryption, "WITH ENCRYPTION requires a Dameng routine target");
    if (ast().damengCalculate && targetProfile().extension != SqlExtension::Dameng)
      fail(*ast().damengCalculate, "FOR CALCULATE requires a Dameng routine target");
    const auto guardOrigin = ast().ifNotExistsOrigin.value_or(ast().origin);
    if (ast().ifNotExists && oracle() && ast().dialect == target &&
        targetProfile().extension != SqlExtension::Dameng) {
      const auto language = options.targetLanguage.value_or(options.language);
      const auto status = featureStatus(target, language, SqlFeature::OracleExistenceGuard);
      if (status != FeatureStatus::Available)
        fail(guardOrigin, "target routine IF NOT EXISTS requires Oracle 19.28 or 23 and later",
             status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                                                             DiagnosticCode::UnsupportedSyntax);
    }
    const bool postgresSql = ast().postgresBody != PostgresRoutineBody::PlPgSql;
    if (target != ast().dialect) {
      if (!ast().postgresDirectives.empty())
        fail(ast().postgresDirectives.front().origin,
             "PL/pgSQL compilation directives require PostgreSQL binding and diagnostic semantics");
      if (postgresSql || ast().postgresSetReturning)
        fail(ast().origin, "PostgreSQL routine result sets require an explicit target mapping");
      if (ast().postgresTrigger)
        fail(ast().origin, "PostgreSQL trigger functions require an explicit target row and trigger mapping");
      if (ast().postgresEventTrigger)
        fail(ast().origin, "PostgreSQL event trigger functions require an explicit target event mapping");
      if (ast().cursors.size() > 1)
        fail(ast().cursors[1].origin,
             "cursor lifetime, FETCH and NOT FOUND require a target dialect mapping");
      for (const auto &node : ast().nodes)
        if (node.cursor && node.cursor->variable)
          fail(node.cursor->origin, "cursor variables require a target cursor mapping");
      if (ast().definer)
        fail(ast().origin,"explicit routine DEFINER requires a target principal mapping");
      if (ast().comment)
        fail(ast().origin,"routine COMMENT requires a target metadata mapping");
      if (ast().ifNotExists)
        fail(guardOrigin, "routine IF NOT EXISTS requires a target deployment policy");
      for (const auto &node : ast().nodes) {
        if (node.kind == ProceduralKind::ExceptionHandler || node.kind == ProceduralKind::TsqlTryCatch ||
            node.kind == ProceduralKind::TsqlThrow || node.kind == ProceduralKind::MySqlHandler ||
            node.kind == ProceduralKind::MySqlCondition || node.kind == ProceduralKind::MySqlSignal ||
            node.kind == ProceduralKind::MySqlResignal || node.kind == ProceduralKind::MySqlGetDiagnostics)
          fail(node.origin, "exception handlers require a target error and rollback policy");
        else if (node.kind == ProceduralKind::MySqlSessionAssignment)
          fail(node.origin, "MySQL session variable assignment needs an explicit target session policy");
      }
    }
    if (ast().volatility == "STABLE" && target != ast().dialect)
      fail(ast().origin, "STABLE snapshot/volatility semantics need an "
                         "explicit target policy");
    if (ast().postgresStrict && !pg())
      fail(ast().origin, "PostgreSQL null-input behavior requires an explicit target policy");
    if (mssql() && ast().securityDefiner)
      fail(ast().origin, "SQL Server EXECUTE AS requires an explicit target "
                         "principal mapping");
    if(ast().dialect==Dialect::PostgreSQL && target!=ast().dialect) {
      auto signature=[&](const auto &type) {
        if(!type.arguments.empty())fail(type.origin,"PostgreSQL routine signature type modifiers are ignored; target constraints could change argument/result semantics");
      };
      if(ast().function)signature(model.syntax.result);
      for(const auto &symbol:model.syntax.symbols)if(symbol.kind==SymbolKind::Parameter)signature(symbol.type);
    }
    if (ast().oracleSubprograms.size() > 1 && (target != Dialect::Oracle || !options.qualifiers.empty()))
      fail(ast().origin, "local PL/SQL subprograms require their original declaration scope");
    if ((ast().oracleRefCursorTypes.size() > 1 || ast().oracleRecordTypes.size() > 1 ||
         ast().oracleCollectionTypes.size() > 1) &&
        (target != Dialect::Oracle || !options.qualifiers.empty()))
      fail(ast().origin, "Oracle local types require preserving their native declarations and scope");
    if (ast().oracleCollectionTypes.size() > 1 && targetProfile().extension != SqlExtension::None)
      fail(ast().origin, "local collection types require the native Oracle procedural type system");
    std::vector<bool> nestedSubprogram(ast().scopes.size());
    for (std::size_t i = 1; i < ast().oracleSubprograms.size(); ++i)
      nestedSubprogram.at(ast().oracleSubprograms[i].declaration.scope) = true;
    for (const auto &scope : ast().scopes)
      if (scope.id && nestedSubprogram[scope.parent]) nestedSubprogram[scope.id] = true;
    const auto lowerRoutineType = [&](auto &syntax) {
      if (syntax.anchor != TypeAnchor::None) {
        if (target != ast().dialect || !options.qualifiers.empty())
          fail(syntax.origin, "anchored type declarations require an explicit target type and reference mapping");
      } else {
        lowerTypeTarget(syntax, ast().dialect, target, errors);
      }
    };
    if (ast().function) lowerRoutineType(model.syntax.result);
    for (std::size_t i = 1; i < model.syntax.symbols.size(); ++i) {
      auto &symbol = model.syntax.symbols[i];
      if (symbol.kind == SymbolKind::Implicit || symbol.kind == SymbolKind::LoopIndex ||
          symbol.kind == SymbolKind::LoopRecord ||
          symbol.kind == SymbolKind::ExceptionStatus || symbol.kind == SymbolKind::OutputParameter) continue;
      if (symbol.sqlServerTableVariable && (!mssql() || !options.qualifiers.empty()))
        fail(symbol.origin, "table-valued parameters and variables require the native SQL Server type identity");
      if (symbol.sqlServerReadOnly && options.targetLanguage && !options.targetLanguage->sqlServerAtLeast(10))
        fail(symbol.origin, "table-valued parameters require SQL Server 2008 or later", DiagnosticCode::UnsupportedVersion);
      lowerRoutineType(symbol.type);
      if (symbol.kind == SymbolKind::Parameter && !ast().oraclePackageBody &&
          !nestedSubprogram[symbol.scope] && symbol.initializer.end > symbol.initializer.begin)
        fail(symbol.origin, "parameter default evaluation and calling "
                            "signatures require explicit mapping");
      if (target != ast().dialect && symbol.mode != ParameterMode::In)
        fail(symbol.origin, "OUT/INOUT calling conventions require explicit "
                            "caller/signature conversion");
      if (symbol.postgresVariadic && !pg())
        fail(symbol.origin, "VARIADIC requires an explicit target calling convention");
    }
    if (!errors.empty())
      throw EmitFailure{errors.front()};
    std::map<std::uint32_t,std::size_t> jumps;
    for (const auto &node : model.nodes) {
      const auto &syntax = node.syntax;
      if (syntax.blockTarget && target!=ast().dialect)
        fail(syntax.origin,"LEAVE targeting a block needs a target control-flow mapping");
      if ((syntax.kind==ProceduralKind::Exit || syntax.kind==ProceduralKind::Continue) && syntax.loop)
        ++jumps[syntax.loop];
      if (syntax.loop && !syntax.loopLabel.empty()) labeledLoops.insert(syntax.loop);
      if (syntax.kind == ProceduralKind::QueryFor && oracle()) {
        labeledLoops.insert(syntax.loop);
        numericLoopScopes.emplace(syntax.scope, syntax.loop);
      }
      if (node.syntax.kind == ProceduralKind::QueryFor && pg() && node.syntax.queryFor &&
          ast().nodes.at(node.syntax.queryFor->source).cursor) {
        labeledLoops.insert(node.syntax.loop);
        numericLoopScopes.emplace(node.syntax.scope, node.syntax.loop);
      }
      if (syntax.kind == ProceduralKind::NumericFor) {
        if (target != ast().dialect)
          fail(syntax.origin, "FOR needs explicit target iteration and loop-index semantics");
        if (oracle() && featureStatus(target, options.targetLanguage.value_or(options.language),
                                      SqlFeature::OracleExtendedIterators) != FeatureStatus::Available) {
          if (syntax.oracleExtendedIterator)
            fail(*syntax.oracleExtendedIterator, "target needs Oracle 21c extended iterator semantics");
          for (const auto &control : syntax.iterationControls)
            for (const auto bound : {control.first, control.upper})
              for (const auto &query : model.nodes.at(bound).code.queries)
                if (std::any_of(query.expressions.begin(), query.expressions.end(),
                      [&](const auto &value) { return value.localSymbol == syntax.target; }))
                  fail(ast().nodes.at(bound).origin, "target does not expose the iterand in its range bounds");
        }
        labeledLoops.insert(syntax.loop);
        numericLoopScopes.emplace(syntax.scope, syntax.loop);
      }
      if (syntax.kind == ProceduralKind::OracleForall) {
        if (!oracle() || targetProfile().extension != SqlExtension::None)
          fail(syntax.origin, "FORALL needs native Oracle bulk binding and exception semantics");
        labeledLoops.insert(syntax.loop);
        numericLoopScopes.emplace(syntax.scope, syntax.loop);
      }
      if (syntax.kind == ProceduralKind::GetDiagnostics && target != ast().dialect)
        fail(syntax.origin, "GET DIAGNOSTICS needs a target row-count and status policy");
    }
    if (mysql()) {
      for (const auto &[loop, count] : jumps)
        if (count) labeledLoops.insert(loop);
      for (const auto &node : model.nodes) {
        const auto &loop = node.syntax;
        if (loop.kind != ProceduralKind::Loop || !loop.loopLabel.empty() || loop.children.size() < 2 ||
            jumps[loop.loop] != 1) continue;
        const auto &exit = model.nodes.at(loop.children.back());
        if (exit.syntax.kind == ProceduralKind::Exit && exit.syntax.loop == loop.loop && !exit.code.empty()) {
          repeatLoops.insert(loop.loop);
          labeledLoops.erase(loop.loop);
        }
      }
    }
    bool returns = false;
    for (std::size_t i = 1; i < model.nodes.size(); ++i) {
      auto &node = model.nodes[i];
      returns |= node.syntax.kind == ProceduralKind::Return && !nestedSubprogram[node.syntax.scope];
      if (target != ast().dialect) {
        if (node.postgresScalarQuery)
          fail(node.syntax.expression, "PL/pgSQL SELECT-tail expressions require explicit target cardinality and null semantics");
        const auto implicit = [&](ProceduralSymbolId symbol) {
          return symbol && ast().symbols.at(symbol).kind == SymbolKind::Implicit;
        };
        if (implicit(node.syntax.target) || (node.syntax.selectInto &&
            std::any_of(node.syntax.selectInto->targets.begin(), node.syntax.selectInto->targets.end(), implicit)))
          fail(node.syntax.origin, "target needs an explicit mapping for the PL/pgSQL FOUND status variable");
        for (const auto &q : node.code.queries)
          for (const auto &e : q.expressions)
            if (implicit(e.localSymbol))
              fail(e.origin, "target needs an explicit mapping for the PL/pgSQL FOUND status variable");
      }
      if (mssql() && ast().dialect != Dialect::SQLServer &&
                     (node.syntax.kind == ProceduralKind::Repeat || node.syntax.kind == ProceduralKind::Loop ||
                      node.syntax.kind == ProceduralKind::Exit || node.syntax.kind == ProceduralKind::Continue))
        fail(node.syntax.origin, "target needs an explicit procedural loop and BREAK mapping");
      if (node.syntax.kind == ProceduralKind::Case)
        validateCase(node);
      if (node.syntax.kind == ProceduralKind::Sql && ast().function && mssql()) {
        const bool nativeAssignment = ast().dialect == Dialect::SQLServer && node.code.roots.size() == 1 &&
            node.code.at(node.code.roots.front() - 1).sqlServerAssignsFromSelect();
        if (!nativeAssignment)
          fail(node.syntax.origin, "SQL Server scalar functions cannot preserve arbitrary table side effects/result sets");
      }
      if (node.syntax.kind == ProceduralKind::Return && !ast().function &&
          mysql())
        fail(node.syntax.origin,
             "procedure RETURN requires an outer LEAVE label rewrite in MySQL");
      if (node.syntax.kind == ProceduralKind::Sql &&
          (ast().dialect == Dialect::Oracle || ast().dialect == Dialect::PostgreSQL)) {
        for (const auto &q : node.code.queries) {
          const bool damengKnownSources = ast().extension == SqlExtension::Dameng &&
              std::all_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
                return table.definition && table.definition->complete;
              });
          if (q.tables.empty() || q.catalogChecked || damengKnownSources) continue;
          std::vector<bool> proceduralScope;
          if (ast().dialect == Dialect::Oracle) {
            // The INSERT target does not supply columns to scalar VALUES
            // expressions. Subqueries and RETURNING have separate scopes.
            // RETURNING INTO destinations also bind outside the row scope.
            proceduralScope.resize(q.expressions.size());
            auto pending = q.returningInto;
            pending.insert(pending.end(), q.oracleBulkSelectInto.begin(), q.oracleBulkSelectInto.end());
            if (q.kind == StatementKind::Insert && q.insertSource == InsertSource::Values)
              for (const auto &row : q.rows) pending.insert(pending.end(), row.begin(), row.end());
            while (!pending.empty()) {
              const auto id = pending.back();
              pending.pop_back();
              if (proceduralScope.at(id)) continue;
              proceduralScope[id] = true;
              const auto &value = q.expressions.at(id);
              pending.insert(pending.end(), value.operands.begin(), value.operands.end());
            }
          }
          for (std::size_t i = 1; i < q.expressions.size(); ++i) {
            const auto &e = q.expressions[i];
            if (e.localSymbol && !e.oracleCollectionSubscript && e.kind != ExprKind::OracleRecordField &&
                !e.oracleProceduralIndex && e.name.size() == 1 &&
                (proceduralScope.empty() || !proceduralScope[i]))
              fail(e.origin, "column/variable ambiguity needs catalog-backed procedural "
                             "resolution; qualify variables with a block/routine label");
          }
        }
      }
      if (node.syntax.discardRows && !pg())
        fail(node.syntax.origin, "PERFORM needs a target mapping for discarded rows and FOUND status");
      if (!postgresSql && node.syntax.kind == ProceduralKind::Sql && !node.syntax.selectInto &&
          !node.syntax.oracleBulkSelect &&
          !node.syntax.discardRows && !node.code.roots.empty() &&
          node.code.queries.at(node.code.roots.front() - 1).kind ==
              StatementKind::Select &&
          !node.code.queries.at(node.code.roots.front() - 1).mysqlSelectInto &&
          !(ast().extension == SqlExtension::Dameng && targetProfile().extension == SqlExtension::Dameng) &&
          (pg() || oracle()))
        fail(node.syntax.origin,
             "bare SELECT result sets need an explicit INTO/PERFORM/REF "
             "CURSOR/return-signature mapping in this procedural target");
      if (target != ast().dialect && !node.code.roots.empty()) {
        const auto &q = node.code.queries.at(node.code.roots[0] - 1);
        if (q.projections.size() == 1 &&
            node.syntax.kind != ProceduralKind::Sql) {
          const auto &e = q.expressions.at(q.projections[0].expression);
          const bool explicitTruth = node.syntax.kind == ProceduralKind::Repeat || node.syntax.kind == ProceduralKind::Exit ||
              node.syntax.kind == ProceduralKind::Continue ||
              (!mysql() && (node.syntax.kind == ProceduralKind::If || node.syntax.kind == ProceduralKind::While ||
                            node.syntax.kind == ProceduralKind::CaseWhen));
          if (explicitTruth && e.type != ValueType::Boolean &&
              e.type != ValueType::Null)
            fail(node.syntax.origin, "procedural truth-value coercion requires "
                                     "an explicit boolean/predicate rewrite");
          ValueType expected = ValueType::Unknown;
          if (node.syntax.kind == ProceduralKind::Return && ast().function)
            expected = typeCategory(ast().result.name, target);
          if ((node.syntax.kind == ProceduralKind::Assign ||
               node.syntax.kind == ProceduralKind::Declare) &&
              node.syntax.target && node.syntax.target < ast().symbols.size())
            expected = typeCategory(ast().symbols[node.syntax.target].type.name,
                                    target);
          auto numeric = [](ValueType t) {
            return t == ValueType::Integer || t == ValueType::Decimal;
          };
          if (expected != ValueType::Unknown && e.type != ValueType::Unknown &&
              e.type != ValueType::Null && e.type != expected &&
              !(numeric(expected) && numeric(e.type)))
            fail(node.syntax.origin,
                 "procedural assignment/return implicit coercion requires an "
                 "explicit typed rewrite");
        }
      }
      lowerSelectInto(node);
      if (target != ast().dialect &&
          std::any_of(node.code.queries.begin(), node.code.queries.end(),
                      [](const auto &query) { return bool(query.transaction); }))
        fail(node.syntax.origin, "routine transaction control requires a target session policy");
      if (!node.code.empty() &&
          !lowerTarget(node.code, target, options, errors))
        throw EmitFailure{errors.front()};
    }
    if (ast().function && !postgresSql && !returns &&
        !(ast().dialect == Dialect::PostgreSQL && postgresFunctionAllowsBareReturn(ast())))
      fail(ast().origin, "scalar function has no RETURN");
    if (ast().function && mssql()) {
      const auto &body = ast().nodes.at(ast().body);
      if (body.children.empty() ||
          ast().nodes.at(body.children.back()).kind != ProceduralKind::Return)
        fail(ast().origin, "SQL Server scalar function requires a final "
                           "RETURN; refusing to invent a return value");
    }
    if (oracle() && (ast().oracleSubprograms.size() > 1 || ast().oracleRecordTypes.size() > 1 ||
                     ast().oracleCollectionTypes.size() > 1)) {
      std::set<std::string> labels;
      for (const auto &scope : ast().scopes)
        if (!scope.label.empty()) labels.insert(scope.label);
      for (const auto &scope : ast().scopes) {
        if (!scope.id) continue;
        auto label = scope.label;
        if (label.empty()) {
          label = blockLabel(scope.id);
          while (!labels.insert(label).second) label += '_';
        }
        oracleBlockLabels.emplace(scope.id, std::move(label));
      }
    }
    std::set<std::string> used;
    for (const auto &node : model.nodes)
      for (const auto &q : node.code.queries)
        for (const auto &e : q.expressions)
          for (const auto &part : e.name)
            used.insert(part);
    for (const auto &symbol : ast().symbols)
      if (symbol.sqlServerTableVariable) used.insert(symbol.name);
    names = options.generation;
    if (ast().damengTrigger) names.compactExpressions = true;
    names.localNames.resize(ast().symbols.size());
    if (ast().dialect == Dialect::PostgreSQL)
      forEachPostgresParameter(ast(), [&](std::size_t ordinal, ProceduralSymbolId id) {
        const auto &parameter = ast().symbols[id];
        if (parameter.name.empty()) {
          if (!pg()) fail(parameter.origin, "unnamed PostgreSQL parameters require a target calling convention");
          names.localNames[id].positional = ordinal;
        }
      });
    for (std::size_t i = 1; i < ast().symbols.size(); ++i) {
      const auto &symbol = ast().symbols[i];
      const bool exceptionStatus = symbol.kind == SymbolKind::ExceptionStatus;
      if (symbol.kind == SymbolKind::Parameter && symbol.name.empty()) continue;
      const bool packageGlobal = ast().oraclePackageBody &&
          symbol.scope == ast().oraclePackageBody->scope;
      const bool keepName = symbol.kind == SymbolKind::Parameter || symbol.kind == SymbolKind::OutputParameter ||
                            symbol.kind == SymbolKind::Implicit || symbol.kind == SymbolKind::CursorParameter ||
                            exceptionStatus || packageGlobal || symbol.sqlServerTableVariable ||
                            (pg() && postgresRefcursor(symbol) &&
                             std::any_of(ast().scopes.at(symbol.scope).cursors.begin(),
                                 ast().scopes.at(symbol.scope).cursors.end(),
                                 [&](const auto cursor) { return ast().cursors.at(cursor).postgresVariable == i; }));
      std::string spelling = keepName ? symbol.name : "nvd_v" + std::to_string(i);
      while (!keepName && used.count(spelling))
        spelling += '_';
      used.insert(spelling);
      if (symbol.kind == SymbolKind::Parameter && mssql() &&
          spelling.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNO"
                                     "PQRSTUVWXYZ0123456789_") !=
              std::string::npos)
        fail(
            symbol.origin,
            "SQL Server parameter name cannot preserve this source identifier");
      auto &n = names.localNames[i];
      n.name = spelling;
      if (pg() || oracle()) {
        if (exceptionStatus)
          n.scope = "nvd_b" + std::to_string(ast().scopes.at(symbol.scope).parent);
        else if (keepName) {
          if (pg() && postgresRefcursor(symbol) && symbol.kind == SymbolKind::Variable)
            n.scope = "nvd_b" + std::to_string(ast().scopes.at(symbol.scope).id);
          else if (oracle() && symbol.kind == SymbolKind::Parameter &&
                   !ast().scopes.at(symbol.scope).label.empty())
            n.scope = ast().scopes.at(symbol.scope).label;
          else if (symbol.kind != SymbolKind::CursorParameter && !ast().anonymousBlock &&
                   !(ast().damengTrigger && !symbol.name.empty() && symbol.name.front() == ':'))
            n.scope = ast().oraclePackageBody ? ast().scopes.at(symbol.scope).label : ast().name.back();
        }
        else if (symbol.kind == SymbolKind::LoopIndex || symbol.kind == SymbolKind::LoopRecord)
          n.scope = "nvd_loop_" + std::to_string(numericLoopScopes.at(symbol.scope));
        else
          n.scope = blockLabel(symbol.scope == 1 ? ast().nodes.at(ast().body).scope : symbol.scope);
      }
    }
  }
  std::vector<Diagnostic> errors;
  std::string mariaDbRowType(const MariaDbRowType &row) {
    if (target != Dialect::MariaDB || ast().dialect != target)
      fail(row.origin, "MariaDB ROW types require a native record mapping");
    std::string sql = "ROW (";
    const char *separator = "";
    for (const auto &field : row.fields) {
      sql += separator + quote(field.name) + " " + type(field.type);
      if (!field.characterSet.empty()) sql += " CHARACTER SET " + quote(field.characterSet);
      if (!field.collation.empty()) sql += " COLLATE " + quote(field.collation);
      separator = ", ";
    }
    return sql + ")";
  }
  std::string declarationType(const ProceduralSymbol &symbol) {
    if (symbol.mariaDbRowType) return mariaDbRowType(*symbol.mariaDbRowType);
    if (symbol.type.anchor == TypeAnchor::None) {
      if (symbol.oracleRefCursorType)
        return scopedOracleType(ast().oracleRefCursorTypes.at(symbol.oracleRefCursorType), symbol.type.name.size() > 1);
      if (symbol.oracleRecordType)
        return scopedOracleType(ast().oracleRecordTypes.at(symbol.oracleRecordType), symbol.type.name.size() > 1);
      if (symbol.oracleCollectionType)
        return scopedOracleType(ast().oracleCollectionTypes.at(symbol.oracleCollectionType), symbol.type.name.size() > 1);
    }
    return type(symbol.type, symbol.typeSource, symbol.typeSourceFields, symbol.typeCursor);
  }
  void declaration(const ProceduralSymbol &symbol,
                   const ProceduralModelNode *initializer) {
    if (symbol.constant && !oracle())
      fail(symbol.origin, "PL/SQL constants require a target constant representation");
    std::string value = variable(symbol.id, false) + (symbol.constant ? " CONSTANT " : " ") +
        declarationType(symbol);
    if (symbol.oracleNotNull) {
      if (!oracle()) fail(symbol.origin, "PL/SQL NOT NULL requires a target variable constraint mapping");
      value += " NOT NULL";
    }
    if (initializer && !initializer->code.empty())
      value += (mysql()   ? " DEFAULT "
                : mssql() ? " = "
                          : " := ") +
               scalar(*initializer);
    line((mysql() || mssql() ? "DECLARE " : "") + value + ";");
  }
  void children(const std::vector<std::uint32_t> &nodes) {
    for (auto id : nodes)
      emit(id);
  }
  void caseBody(const std::vector<std::uint32_t> &nodes) {
    ++indent;
    if (nodes.empty())
      line(mysql() ? "DO 0;" : "NULL;");
    else
      children(nodes);
    --indent;
  }
  void block(std::uint32_t id, bool outer = false) {
    const auto &block = ast().nodes.at(id);
    const auto label = blockLabel(block.scope);
    const bool sqlServerSource = ast().dialect == Dialect::SQLServer;
    if (pg() || oracle())
      line("<<" + quote(label) + ">>");
    const auto isDeclaration = [&](std::uint32_t id) {
      const auto kind = ast().nodes.at(id).kind;
      return kind == ProceduralKind::Declare ||
          ((pg() || oracle()) && kind == ProceduralKind::CursorDeclare) ||
          (oracle() && (kind == ProceduralKind::OracleRefCursorDeclaration ||
                        kind == ProceduralKind::OracleRecordDeclaration ||
                        kind == ProceduralKind::OracleCollectionDeclaration ||
                        kind == ProceduralKind::OracleLocalSubprogram));
    };
    std::vector<std::uint32_t> declarations;
    for (auto child : block.children)
      if (isDeclaration(child)) declarations.push_back(child);
    if ((pg() || oracle()) &&
        ((!declarations.empty() && !sqlServerSource) ||
         (outer && sqlServerSource &&
          ast().symbols.size() > ast().parameters.size() + 1))) {
      line("DECLARE");
      ++indent;
      if (outer && sqlServerSource) {
        for (std::size_t i = 1; i < ast().symbols.size(); ++i)
          if (ast().symbols[i].kind == SymbolKind::Variable)
            declaration(ast().symbols[i], nullptr);
      } else
        for (auto child : declarations) {
          const auto &node = model.nodes[child];
          if (node.syntax.kind == ProceduralKind::CursorDeclare ||
              node.syntax.kind == ProceduralKind::OracleRefCursorDeclaration ||
              node.syntax.kind == ProceduralKind::OracleRecordDeclaration ||
              node.syntax.kind == ProceduralKind::OracleCollectionDeclaration ||
              node.syntax.kind == ProceduralKind::OracleLocalSubprogram)
            emit(child);
          else declaration(ast().symbols[node.syntax.target], &node);
        }
      --indent;
    }
    const auto &sourceLabel=ast().scopes.at(block.scope).label;
    const bool labeled=mysql() && isMySqlDialect(ast().dialect) && !sourceLabel.empty();
    line(labeled?quote(sourceLabel)+": BEGIN":"BEGIN");
    ++indent;
    if (mysql()) {
      if (outer && sqlServerSource) {
        for (std::size_t i = 1; i < ast().symbols.size(); ++i)
          if (ast().symbols[i].kind == SymbolKind::Variable)
            declaration(ast().symbols[i], nullptr);
      } else
        for (auto child : declarations)
          declaration(ast().symbols[ast().nodes[child].target],
                      &model.nodes[child]);
    }
    bool any = false;
    for (auto child : block.children) {
      if (isDeclaration(child) && !mssql() && !sqlServerSource)
        continue;
      emit(child);
      any = true;
    }
    if (!any && !labeled)
      line(mysql() ? "DO 0;" : mssql() ? ";" : "NULL;");
    --indent;
    if (!block.handlers.empty()) {
      line("EXCEPTION");
      ++indent;
      children(block.handlers);
      --indent;
    }
    line("END" + (labeled?" "+quote(sourceLabel):std::string{}) + (mssql()?std::string{}:std::string(";")));
  }
  std::string exceptionCondition(const ExceptionCondition &item) {
    using Kind = ExceptionConditionKind;
    switch (item.kind) {
    case Kind::Named:
      if (item.name.empty()) fail(item.origin, "exception condition name is missing");
      return (firebird() ? "EXCEPTION " : "") + qualified(item.name);
    case Kind::SqlState:
      if (item.sqlState.size() != 5 ||
          item.sqlState.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
        fail(item.origin, "invalid SQLSTATE condition");
      return "SQLSTATE '" + item.sqlState + "'";
    case Kind::Others:
      if (mysql()) fail(item.origin, "OTHERS is not a MySQL handler condition");
      return firebird() ? "ANY" : "OTHERS";
    case Kind::FirebirdSqlCode:
      if (!firebird()) fail(item.origin, "SQLCODE condition requires Firebird");
      return "SQLCODE " + std::to_string(item.firebirdSqlCode);
    case Kind::FirebirdGdsCode:
      if (!firebird() || item.name.size() != 1) fail(item.origin, "invalid Firebird GDSCODE condition");
      return "GDSCODE " + quote(item.name.front());
    case Kind::MySqlErrorCode:
      if (!mysql() || !item.errorCode) fail(item.origin, "invalid MySQL handler error code");
      return std::to_string(item.errorCode);
    case Kind::SqlWarning:
      if (!mysql()) fail(item.origin, "SQLWARNING requires a MySQL-family handler");
      return "SQLWARNING";
    case Kind::NotFound:
      if (!mysql()) fail(item.origin, "NOT FOUND requires a MySQL-family handler");
      return "NOT FOUND";
    case Kind::SqlException:
      if (!mysql()) fail(item.origin, "SQLEXCEPTION requires a MySQL-family handler");
      return "SQLEXCEPTION";
    }
    fail(item.origin, "unknown exception condition");
  }
  std::string dynamicTarget(const ProceduralWriteTarget &destination) {
    auto name = variable(destination.symbol, destination.field.has_value());
    if (destination.field) name += "." + quote(*destination.field);
    for (const auto &field : destination.fieldPath) name += "." + quote(field);
    return name;
  }
  std::string cursorCall(const CursorUse &site) {
    std::string query = site.variable ? variable(site.variable)
                                             : quote(ast().cursors.at(site.cursor).name);
    if (!site.oracleQualifier.empty())
      query = quote(blockLabel(ast().cursors.at(site.cursor).scope)) + "." + query;
    std::string separator = "(";
    for (const auto &argument : site.arguments) {
      query += separator;
      if (!argument.name.empty()) query += quote(argument.name) + " => ";
      query += scalar(model.nodes.at(argument.expression));
      separator = ", ";
    }
    if (!site.arguments.empty()) query += ")";
    return query;
  }
  std::string queryForSource(const ProceduralModelNode &source) {
    if (source.syntax.dynamicSqlArguments) return postgresDynamicCommand(source);
    if (source.syntax.oracleCursorIteration && source.syntax.oracleDynamicSql)
      return "(" + oracleDynamicCommand(source) + ")";
    if (source.syntax.cursor) {
      auto call = cursorCall(*source.syntax.cursor);
      return source.syntax.oracleCursorIteration && source.syntax.oracleCursorIteration->parenthesized
          ? "(" + call + ")" : call;
    }
    auto generated = generateSql(source.code, targetProfile(), names);
    if (!generated.ok()) throw EmitFailure{generated.diagnostics.front()};
    const auto end = generated.sql.find_last_not_of(" \t\r\n");
    if (end == std::string::npos || generated.sql[end] != ';')
      fail(source.syntax.origin, "missing query in FOR loop");
    generated.sql.erase(end);
    return oracle() ? "(" + generated.sql + ")" : std::move(generated.sql);
  }
  void oracleFetch(const ProceduralAstNode &node, const std::string &cursor) {
    const auto &use = *node.cursor;
    std::string sql = "FETCH " + cursor;
    const auto append = [&](std::string_view prefix, const std::string &value) {
      if (sql.size() + prefix.size() + value.size() > options.generation.maxBytes)
        fail(node.origin, "FETCH exceeds the SQL byte limit", DiagnosticCode::ResourceLimit);
      sql += prefix;
      sql += value;
    };
    if (const auto &bulk = use.oracleBulkFetch) {
      if (ast().dialect != Dialect::Oracle || ast().extension != SqlExtension::None ||
          targetProfile().extension != SqlExtension::None || bulk->targets.empty())
        fail(node.origin, "FETCH BULK COLLECT requires native Oracle PL/SQL");
      std::string_view separator = " BULK COLLECT INTO ";
      for (const auto id : bulk->targets) {
        append(separator, scalar(model.nodes.at(id)));
        separator = ", ";
      }
      if (bulk->limit) append(" LIMIT ", scalar(model.nodes.at(bulk->limit)));
    } else {
      if (use.destinations.empty()) fail(node.origin, "FETCH requires an INTO destination");
      std::string_view separator = " INTO ";
      for (const auto &destination : use.destinations) {
        append(separator, dynamicTarget(destination));
        separator = ", ";
      }
    }
    line(sql + ";");
  }
  std::string postgresScroll(PgCursorScroll scroll) const {
    return scroll == PgCursorScroll::Yes ? " SCROLL" :
           scroll == PgCursorScroll::No ? " NO SCROLL" : "";
  }
  void postgresCursor(const ProceduralModelNode &node) {
    const auto &n = node.syntax;
    const auto &site = *n.cursor;
    if (!pg() || ast().dialect != Dialect::PostgreSQL)
      fail(n.origin, "PL/pgSQL cursor operations require PostgreSQL");
    if (n.kind == ProceduralKind::CursorDeclare) {
      const auto &definition = ast().cursors.at(site.cursor);
      auto heading = variable(definition.postgresVariable, false) + postgresScroll(definition.scroll) + " CURSOR";
      std::string separator = "(";
      for (const auto &formal : definition.parameters) {
        const auto &parameter = ast().symbols.at(formal.symbol);
        heading += separator + variable(formal.symbol, false) + " " + type(parameter.type, parameter.typeSource);
        separator = ", ";
      }
      if (!definition.parameters.empty()) heading += ')';
      const auto generated = generateSql(node.code, targetProfile(), names);
      if (!generated.ok()) throw EmitFailure{generated.diagnostics.front()};
      line(heading + " FOR " + generated.sql);
      return;
    }
    const auto cursor = variable(site.variable);
    if (n.kind == ProceduralKind::CursorOpen) {
      if (site.cursor) {
        line("OPEN " + cursorCall(site) + ";");
      } else {
        const auto head = "OPEN " + cursor + postgresScroll(site.openScroll) + " FOR ";
        if (n.dynamicSqlArguments) {
          line(head + postgresDynamicCommand(node) + ";");
        } else {
          const auto generated = generateSql(node.code, targetProfile(), names);
          if (!generated.ok()) throw EmitFailure{generated.diagnostics.front()};
          line(head + generated.sql);
        }
      }
      return;
    }
    if (n.kind == ProceduralKind::CursorClose) {
      line("CLOSE " + cursor + ";");
      return;
    }
    const bool fetch = n.kind == ProceduralKind::CursorFetch;
    auto command = std::string(fetch ? "FETCH " : "MOVE ");
    if (site.movement) {
      const auto &move = *site.movement;
      command += pgCursorDirectionName(move.direction);
      if (move.count) command += " " + scalar(model.nodes.at(move.count));
      if (move.all) command += " ALL";
      command += " FROM ";
    }
    command += cursor;
    if (fetch) {
      std::string separator = " INTO ";
      for (const auto &destination : site.destinations) {
        command += separator + dynamicTarget(destination);
        separator = ", ";
      }
    }
    line(command + ";");
  }
  std::string postgresDynamicCommand(const ProceduralModelNode &node) {
    const auto &n = node.syntax;
    std::string sql = "EXECUTE " + scalar(node);
    if (n.postgresDynamicInto) {
      const auto &into = *n.postgresDynamicInto;
      std::string separator = into.strict ? " INTO STRICT " : " INTO ";
      for (const auto &destination : into.targets) {
        sql += separator + dynamicTarget(destination);
        separator = ", ";
      }
    }
    std::string separator = " USING ";
    for (const auto argument : *n.dynamicSqlArguments) {
      sql += separator + scalar(model.nodes.at(argument));
      separator = ", ";
    }
    return sql;
  }
  std::string oracleDynamicCommand(const ProceduralModelNode &node,
                                   std::string commandPrefix = "EXECUTE IMMEDIATE ") {
    if (!oracle() || ast().dialect != Dialect::Oracle)
      fail(node.syntax.origin, "PL/SQL dynamic SQL requires Oracle runtime binding semantics");
    using Destination = OracleDynamicDestination;
    const auto &command = *node.syntax.oracleDynamicSql;
    const bool returning = command.destination == Destination::Returning ||
                           command.destination == Destination::ReturningBulk;
    const bool bulk = command.destination == Destination::ReturningBulk ||
                      command.destination == Destination::SelectBulk;
    std::string sql = std::move(commandPrefix) + scalar(node);
    const auto into = [&] {
      if (returning) sql += " RETURNING";
      if (bulk) sql += " BULK COLLECT";
      std::string separator = " INTO ";
      for (const auto &target : command.targets) {
        sql += separator + dynamicTarget(target);
        separator = ", ";
      }
    };
    if (!returning && command.destination != Destination::None) into();
    std::string separator = " USING ";
    for (const auto &binding : command.binds) {
      sql += separator;
      if (binding.mode == ParameterMode::Out) sql += "OUT ";
      else if (binding.mode == ParameterMode::InOut) sql += "IN OUT ";
      if (const auto *output = std::get_if<ProceduralWriteTarget>(&binding.value))
        sql += dynamicTarget(*output);
      else
        sql += scalar(model.nodes.at(std::get<std::uint32_t>(binding.value)));
      separator = ", ";
    }
    if (returning) into();
    return sql;
  }
  std::string firebirdDynamicCommand(const ProceduralModelNode &node) {
    const auto &command = *node.syntax.firebirdDynamicSql;
    auto sql = std::string("EXECUTE STATEMENT ");
    auto expression = scalar(node);
    if (command.bindings.empty()) {
      sql += expression;
    } else {
      sql += "(" + expression + ") (";
      const char *separator = "";
      for (const auto &binding : command.bindings) {
        sql += separator;
        if (binding.excess) sql += "EXCESS ";
        if (binding.name) sql += *binding.name + " := ";
        sql += scalar(model.nodes.at(binding.value));
        separator = ", ";
      }
      sql += ')';
    }
    if (command.dataSource) sql += " ON EXTERNAL DATA SOURCE " + scalar(model.nodes.at(command.dataSource));
    if (command.transaction == FirebirdDynamicTransaction::Common) sql += " WITH COMMON TRANSACTION";
    if (command.transaction == FirebirdDynamicTransaction::Autonomous) sql += " WITH AUTONOMOUS TRANSACTION";
    if (command.callerPrivileges) sql += " WITH CALLER PRIVILEGES";
    if (command.user) sql += " AS USER " + scalar(model.nodes.at(command.user));
    if (command.password) sql += " PASSWORD " + scalar(model.nodes.at(command.password));
    if (command.role) sql += " ROLE " + scalar(model.nodes.at(command.role));
    const char *separator = " INTO ";
    for (const auto &target : command.targets) {
      sql += separator + dynamicTarget(target);
      separator = ", ";
    }
    return sql;
  }
  std::string firebirdForSource(const ProceduralModelNode &source) {
    if (source.syntax.firebirdDynamicSql) return firebirdDynamicCommand(source);
    const auto &loop = *source.syntax.firebirdForSelect;
    auto query = generateSql(source.code, targetProfile(), names);
    if (!query.ok()) throw EmitFailure{query.diagnostics.front()};
    if (!query.sql.empty() && query.sql.back() == ';') query.sql.pop_back();
    const char *separator = " INTO ";
    for (const auto &destination : loop.targets) {
      query.sql += separator + dynamicTarget(destination);
      separator = ", ";
    }
    if (loop.cursor) query.sql += " AS CURSOR " + quote(ast().cursors.at(loop.cursor).name);
    return query.sql;
  }
  std::string firebirdSymbol(const ProceduralSymbol &symbol) {
    auto rendered = variable(symbol.id, false) + " " + declarationType(symbol);
    if (symbol.firebirdNotNull) rendered += " NOT NULL";
    if (symbol.firebirdCollation) rendered += " COLLATE " + quote(*symbol.firebirdCollation);
    return rendered;
  }
  void firebirdNode(const ProceduralModelNode &node) {
    const auto &statement = node.syntax;
    const auto label = [&](std::string_view prefix, std::string_view suffix) {
      return statement.loopLabel.empty() ? std::string{} : std::string(prefix) + quote(statement.loopLabel) + std::string(suffix);
    };
    switch (statement.kind) {
    case ProceduralKind::Block: {
      const auto declaration = [&](std::uint32_t id) {
        const auto kind = model.nodes.at(id).syntax.kind;
        return kind == ProceduralKind::Declare || kind == ProceduralKind::CursorDeclare;
      };
      for (const auto id : statement.children)
        if (declaration(id)) emit(id);
      line("BEGIN");
      ++indent;
      for (const auto id : statement.children)
        if (!declaration(id)) emit(id);
      children(statement.handlers);
      --indent;
      line("END");
      break;
    }
    case ProceduralKind::Declare: {
      auto sql = "DECLARE VARIABLE " + firebirdSymbol(ast().symbols.at(statement.target));
      if (!node.code.empty()) sql += " = " + scalar(node);
      line(sql + ";");
      break;
    }
    case ProceduralKind::Assign:
      line(assignmentDestination(statement) + " = " + scalar(node) + ";");
      break;
    case ProceduralKind::If:
      line("IF (" + scalar(node) + ") THEN");
      ++indent;
      children(statement.children);
      --indent;
      if (!statement.otherwise.empty()) {
        line("ELSE");
        ++indent;
        children(statement.otherwise);
        --indent;
      }
      break;
    case ProceduralKind::While:
      line(label("", ": ") + "WHILE (" + scalar(node) + ") DO");
      ++indent;
      children(statement.children);
      --indent;
      break;
    case ProceduralKind::QueryFor: {
      const auto &source = model.nodes.at(statement.queryFor->source);
      line(label("", ": ") + "FOR " + firebirdForSource(source) + " DO");
      ++indent;
      children(statement.children);
      --indent;
      break;
    }
    case ProceduralKind::ExecuteDynamic:
      line(firebirdDynamicCommand(node) + ";");
      break;
    case ProceduralKind::FirebirdAutonomousTransaction:
      line("IN AUTONOMOUS TRANSACTION DO");
      ++indent;
      children(statement.children);
      --indent;
      break;
    case ProceduralKind::ExceptionHandler: {
      std::string heading = "WHEN ";
      const char *separator = "";
      for (const auto &condition : statement.conditions) {
        heading += separator + exceptionCondition(condition);
        separator = ", ";
      }
      line(heading + " DO");
      ++indent;
      children(statement.children);
      --indent;
      break;
    }
    case ProceduralKind::FirebirdRaise: {
      auto sql = "EXCEPTION " + quote(statement.conditionName);
      if (!statement.children.empty()) {
        sql += " USING (";
        const char *separator = "";
        for (const auto id : statement.children) {
          sql += separator + scalar(model.nodes.at(id));
          separator = ", ";
        }
        sql += ")";
      } else if (!node.code.empty()) {
        sql += " " + scalar(node);
      }
      line(sql + ";");
      break;
    }
    case ProceduralKind::Rethrow:
      line("EXCEPTION;");
      break;
    case ProceduralKind::Return:
      line("RETURN " + scalar(node) + ";");
      break;
    case ProceduralKind::CursorDeclare: {
      const auto &cursor = ast().cursors.at(statement.cursor->cursor);
      auto query = generateSql(node.code, targetProfile(), names);
      if (!query.ok()) throw EmitFailure{query.diagnostics.front()};
      if (!query.sql.empty() && query.sql.back() == ';') query.sql.pop_back();
      const auto scrolling = cursor.scroll == PgCursorScroll::Yes ? " SCROLL" :
          cursor.scroll == PgCursorScroll::No ? " NO SCROLL" : "";
      line("DECLARE " + quote(cursor.name) + scrolling + " CURSOR FOR (" + query.sql + ");");
      break;
    }
    case ProceduralKind::CursorOpen:
    case ProceduralKind::CursorClose:
    case ProceduralKind::CursorFetch: {
      const auto &use = *statement.cursor;
      const auto cursor = quote(ast().cursors.at(use.cursor).name);
      if (statement.kind != ProceduralKind::CursorFetch) {
        line(std::string(statement.kind == ProceduralKind::CursorOpen ? "OPEN " : "CLOSE ") + cursor + ";");
        break;
      }
      std::string sql = "FETCH ";
      if (use.movement) {
        sql += pgCursorDirectionName(use.movement->direction);
        if (use.movement->count) sql += " " + scalar(model.nodes.at(use.movement->count));
        sql += " FROM ";
      }
      sql += cursor;
      const char *separator = " INTO ";
      for (const auto &destination : use.destinations) {
        sql += separator + dynamicTarget(destination);
        separator = ", ";
      }
      line(sql + ";");
      break;
    }
    case ProceduralKind::Exit:
      line("LEAVE" + label(" ", "") + ";");
      break;
    case ProceduralKind::Continue:
      line("CONTINUE" + label(" ", "") + ";");
      break;
    case ProceduralKind::FirebirdExit:
      line("EXIT;");
      break;
    case ProceduralKind::FirebirdSuspend:
      line("SUSPEND;");
      break;
    case ProceduralKind::Sql: {
      auto sql = generateSql(node.code, targetProfile(), names);
      if (!sql.ok()) throw EmitFailure{sql.diagnostics.front()};
      if (const auto &into = statement.firebirdReturningInto) {
        if (!sql.sql.empty() && sql.sql.back() == ';') sql.sql.pop_back();
        const char *separator = into->procedure ? " RETURNING_VALUES (" : " INTO ";
        for (const auto &destination : into->targets) {
          sql.sql += separator + dynamicTarget(destination);
          separator = ", ";
        }
        if (into->procedure) sql.sql += ')';
        sql.sql += ';';
      }
      line(sql.sql);
      break;
    }
    default:
      fail(statement.origin, "Firebird PSQL statement has no verified native emitter");
    }
  }
  void firebirdRoutine() {
    const auto &module = *ast().firebirdModule;
    auto heading = ast().anonymousBlock ? std::string{"EXECUTE BLOCK"} : std::string{};
    if (!ast().anonymousBlock) {
      switch (ast().action) {
      case RoutineDefinitionAction::Create: heading = "CREATE "; break;
      case RoutineDefinitionAction::CreateOrAlter: heading = "CREATE OR ALTER "; break;
      case RoutineDefinitionAction::Recreate: heading = "RECREATE "; break;
      case RoutineDefinitionAction::Alter: heading = "ALTER "; break;
      case RoutineDefinitionAction::CreateOrReplace:
        fail(ast().origin, "Firebird uses CREATE OR ALTER");
      }
      heading += module.trigger ? "TRIGGER " : ast().function ? "FUNCTION " : "PROCEDURE ";
      heading += qualified(ast().name);
    }
    if (const auto &trigger = module.trigger) {
      if (!trigger->relation.empty()) heading += " FOR " + quote(trigger->relation);
      if (trigger->active) heading += *trigger->active ? " ACTIVE" : " INACTIVE";
      if (trigger->timing) {
        heading += " ";
        heading += triggerTimingName(*trigger->timing);
        const char *separator = " ";
        for (const auto event : trigger->events) {
          heading += separator;
          heading += triggerEventName(event);
          separator = " OR ";
        }
      }
      if (trigger->databaseEvent) heading += " ON " + std::string(firebirdDatabaseEventName(*trigger->databaseEvent));
      if (trigger->position) heading += " POSITION " + std::to_string(*trigger->position);
      if (trigger->dropSecurity) heading += " DROP SQL SECURITY";
    }
    const auto parameters = [&](const auto &ids, bool input) {
      heading += " (";
      for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i) heading += ", ";
        heading += firebirdSymbol(ast().symbols.at(ids[i]));
        if (!input) continue;
        if (ast().anonymousBlock) heading += " = ?";
        else if (const auto initializer = module.inputDefaults.at(i))
          heading += " DEFAULT " + scalar(model.nodes.at(initializer));
      }
      heading += ')';
    };
    if (!ast().parameters.empty()) parameters(ast().parameters, true);
    if (ast().function) {
      heading += " RETURNS " + type(ast().result);
      if (module.resultCollation) heading += " COLLATE " + quote(*module.resultCollation);
      if (ast().deterministic) heading += " DETERMINISTIC";
    } else if (!module.outputs.empty()) {
      heading += " RETURNS";
      parameters(module.outputs, false);
    }
    if (module.securityDefiner)
      heading += *module.securityDefiner ? " SQL SECURITY DEFINER" : " SQL SECURITY INVOKER";
    if (ast().body) {
      line(heading + " AS");
      emit(ast().body);
    } else line(heading);
  }
  void emit(std::uint32_t id) {
    if (++emissionVisits > options.generation.maxVisits ||
        emissionDepth >=
            std::min<std::size_t>(256, options.generation.maxNesting) ||
        !emitting.insert(id).second)
      throw EmitFailure{{DiagnosticCode::ResourceLimit, ast().origin,
                         "routine emission depth/visit/cycle budget exceeded"}};
    ++emissionDepth;
    struct Leave {
      std::size_t &depth;
      std::set<std::uint32_t> &active;
      std::uint32_t id;
      ~Leave() {
        --depth;
        active.erase(id);
      }
    } leave{emissionDepth, emitting, id};
    const auto &node = model.nodes.at(id);
    const auto &n = node.syntax;
    if (firebird()) {
      firebirdNode(node);
      return;
    }
    switch (n.kind) {
    case ProceduralKind::Block:
      block(id);
      break;
    case ProceduralKind::Declare:
      if (mssql())
        declaration(ast().symbols[n.target], &node);
      else if (ast().dialect == Dialect::SQLServer && !node.code.empty())
        line((mysql() ? "SET " : "") + variable(n.target, false) +
             (mysql() ? " = " : " := ") + scalar(node) + ";");
      break;
    case ProceduralKind::OracleRefCursorDeclaration: {
      const auto &definition = ast().oracleRefCursorTypes.at(n.oracleRefCursor);
      auto declaration = "TYPE " + quote(definition.name) + " IS REF CURSOR";
      if (definition.resultRecord)
        declaration += " RETURN " + scopedOracleType(
            ast().oracleRecordTypes.at(definition.resultRecord), definition.result->name.size() > 1);
      else if (definition.result)
        declaration += " RETURN " + type(*definition.result, definition.resultSymbol, {}, definition.resultCursor);
      line(declaration + ";");
      break;
    }
    case ProceduralKind::OracleRecordDeclaration: {
      const auto &definition = ast().oracleRecordTypes.at(n.oracleRecord);
      line("TYPE " + quote(definition.name) + " IS RECORD (");
      ++indent;
      for (std::size_t i = 0; i < definition.fields.size(); ++i) {
        const auto &field = definition.fields[i];
        auto row = quote(field.name) + " ";
        row += field.recordType && field.type.anchor == TypeAnchor::None
            ? scopedOracleType(ast().oracleRecordTypes.at(field.recordType), field.type.name.size() > 1)
            : type(field.type, field.typeSource, field.typeSourceFields, field.typeCursor);
        if (field.notNull) row += " NOT NULL";
        if (field.initializer) row += " := " + scalar(model.nodes.at(field.initializer));
        if (i + 1 < definition.fields.size()) row += ",";
        line(row);
      }
      --indent;
      line(");");
      break;
    }
    case ProceduralKind::OracleCollectionDeclaration: {
      const auto &definition = ast().oracleCollectionTypes.at(n.oracleCollection);
      auto declaration = "TYPE " + quote(definition.name) + " IS ";
      if (definition.varrayLimit)
        declaration += "VARRAY(" + std::to_string(*definition.varrayLimit) + ")";
      else declaration += "TABLE";
      declaration += " OF ";
      if (definition.element.anchor == TypeAnchor::None && definition.elementRecord)
        declaration += scopedOracleType(ast().oracleRecordTypes.at(definition.elementRecord),
                                        definition.element.name.size() > 1);
      else if (definition.element.anchor == TypeAnchor::None && definition.elementCollection)
        declaration += scopedOracleType(ast().oracleCollectionTypes.at(definition.elementCollection),
                                        definition.element.name.size() > 1);
      else declaration += type(definition.element, definition.elementSource,
                               definition.elementSourceFields, definition.elementCursor);
      if (definition.elementNotNull) declaration += " NOT NULL";
      if (definition.index)
        declaration += " INDEX BY " + type(*definition.index, definition.indexSource, definition.indexSourceFields);
      line(declaration + ";");
      break;
    }
    case ProceduralKind::OracleLocalSubprogram: {
      const auto &local = ast().oracleSubprograms.at(n.oracleSubprogram);
      const auto &member = local.declaration;
      auto signature = std::string(member.function ? "FUNCTION " : "PROCEDURE ") + quote(member.name);
      std::string separator = "(";
      for (std::size_t i = 0; i < member.parameters.size(); ++i) {
        const auto &parameter = ast().symbols.at(member.parameters[i]);
        signature += separator + quote(parameter.name) +
            (parameter.mode == ParameterMode::Out ? " OUT " :
             parameter.mode == ParameterMode::InOut ? " IN OUT " : " IN ");
        if (parameter.nocopy) signature += "NOCOPY ";
        signature += declarationType(parameter);
        if (local.defaults.at(i)) signature += " DEFAULT " + scalar(model.nodes.at(local.defaults[i]));
        separator = ", ";
      }
      if (!member.parameters.empty()) signature += ")";
      if (member.function) signature += " RETURN " +
          type(member.result, member.resultTypeSource, local.resultTypeFields);
      if (local.deterministic) signature += " DETERMINISTIC";
      if (!member.body) {
        line(signature + ";");
        break;
      }
      line(signature + " IS");
      line("BEGIN");
      ++indent;
      block(member.body, true);
      --indent;
      line("END " + quote(member.name) + ";");
      break;
    }
    case ProceduralKind::OracleParameterDefault:
    case ProceduralKind::OracleRecordFieldDefault:
      fail(n.origin, "a declaration default must be emitted inside its declaration");
    case ProceduralKind::Assign: {
      auto operation = mysql() || mssql() ? std::string_view{"="} : std::string_view{":="};
      if (n.sqlServerOperation != SqlServerScalarOperator::Assign) {
        if (!mssql() || ast().dialect != target)
          fail(n.origin, "SQL Server compound assignment needs exact target operator and assignment conversion semantics");
        operation = sqlServerScalarOperatorName(n.sqlServerOperation);
        if (operation.empty()) fail(n.origin, "unrecognized SQL Server assignment operator");
      }
      line((mysql() || mssql() ? "SET " : "") + assignmentDestination(n) + " " +
           std::string(operation) + " " + assignmentValue(node) + ";");
      break;
    }
    case ProceduralKind::MySqlSetAssignments: {
      if (!mysql() || target != ast().dialect)
        fail(n.origin, "multiple SET assignments require the source dialect's execution and error order");
      append(std::string(std::size_t(indent) * 2, ' '));
      const char *separator = "SET ";
      for (const auto assignment : n.children) {
        if (++emissionVisits > options.generation.maxVisits)
          fail(n.origin, "routine SET generation exceeds the visit limit", DiagnosticCode::ResourceLimit);
        const auto &item = model.nodes.at(assignment);
        if (item.syntax.kind != ProceduralKind::Assign && item.syntax.kind != ProceduralKind::MySqlSessionAssignment)
          fail(item.syntax.origin, "invalid assignment inside routine SET");
        append(separator);
        append(assignmentDestination(item.syntax));
        append(" = ");
        append(assignmentValue(item));
        separator = ", ";
      }
      append(";\n");
      break;
    }
    case ProceduralKind::Return:
    case ProceduralKind::ReturnNext:
      line(std::string(n.kind == ProceduralKind::ReturnNext ? "RETURN NEXT" : "RETURN") +
           (node.code.empty() ? std::string{} : " " + scalar(node)) + ";");
      break;
    case ProceduralKind::Null:
      line(mysql() ? "DO 0;" : mssql() ? ";" : "NULL;");
      break;
    case ProceduralKind::SetNoCountOn:
    case ProceduralKind::SetNoCountOff:
      if (!mssql() || ast().dialect != Dialect::SQLServer || ast().function)
        fail(n.origin, "SET NOCOUNT has no equivalent routine setting in the target dialect");
      line(n.kind == ProceduralKind::SetNoCountOn ? "SET NOCOUNT ON;" : "SET NOCOUNT OFF;");
      break;
    case ProceduralKind::DynamicSqlArgument:
      fail(n.origin, "dynamic SQL argument must be emitted by its enclosing statement");
    case ProceduralKind::DamengTriggerCondition:
      fail(n.origin, "WHEN belongs to a Dameng trigger header");
    case ProceduralKind::ExecuteDynamic:
    case ProceduralKind::ReturnQuery:
    case ProceduralKind::SqlServerTableDeclaration:
    case ProceduralKind::Sql: {
      if (n.oracleDynamicSql) {
        line(oracleDynamicCommand(node) + ";");
        break;
      }
      if (n.dynamicSqlArguments) {
        if (!pg() || ast().dialect != Dialect::PostgreSQL)
          fail(n.origin, "PL/pgSQL dynamic SQL requires the source dialect's runtime binding semantics");
        const auto sql = postgresDynamicCommand(node);
        line((n.kind == ProceduralKind::ReturnQuery ? "RETURN QUERY " : "") + sql + ";");
        break;
      }
      if (n.oracleProcedureInvocation && !oracle())
        fail(n.origin, "direct PL/SQL procedure calls require Oracle name and parameter semantics");
      auto sql = generateSql(node.code, targetProfile(), names);
      if (!sql.ok())
        throw EmitFailure{sql.diagnostics.front()};
      if (n.oracleProcedureInvocation) {
        if (sql.sql.rfind("CALL ", 0) != 0)
          fail(n.origin, "missing CALL model for PL/SQL procedure invocation");
        sql.sql.erase(0, 5);
        if (*n.oracleProcedureInvocation == OracleProcedureInvocation::Bare) {
          const auto parentheses = sql.sql.rfind("();");
          if (parentheses == std::string::npos)
            fail(n.origin, "a bare PL/SQL procedure invocation cannot have arguments");
          sql.sql.erase(parentheses, 2);
        }
      }
      if (n.discardRows) {
        if (sql.sql.rfind("SELECT ", 0) != 0)
          fail(n.origin, "PERFORM needs a SELECT projection in this subset");
        sql.sql.replace(0, 6, "PERFORM");
      }
      line((n.kind == ProceduralKind::ReturnQuery ? "RETURN QUERY " : "") + sql.sql);
      break;
    }
    case ProceduralKind::If:
      line("IF " + scalar(node) + (mssql() ? "" : " THEN"));
      if (mssql()) {
        auto branch = [&](const auto &childrenIds) {
          if (childrenIds.size() == 1) {
            const auto child = childrenIds.front();
            const auto kind = model.nodes.at(child).syntax.kind;
            if (kind == ProceduralKind::Block) {
              emit(child);
              return;
            }
            if (kind == ProceduralKind::If && n.otherwise.empty()) {
              // No outer ELSE can bind to the nested IF, so a synthetic block is unnecessary.
              ++indent;
              emit(child);
              --indent;
              return;
            }
          }
          line("BEGIN");
          ++indent;
          children(childrenIds);
          --indent;
          line("END");
        };
        branch(n.children);
        if (!n.otherwise.empty()) {
          line("ELSE");
          branch(n.otherwise);
        }
      } else {
        ++indent;
        children(n.children);
        --indent;
        if (!n.otherwise.empty()) {
          line("ELSE");
          ++indent;
          children(n.otherwise);
          --indent;
        }
        line("END IF;");
      }
      break;
    case ProceduralKind::Case:
      line(node.code.empty() ? "CASE" : "CASE " + scalar(node));
      ++indent;
      children(n.children);
      if (n.hasElse) {
        line("ELSE");
        caseBody(n.otherwise);
      }
      --indent;
      line("END CASE;");
      break;
    case ProceduralKind::CaseWhen: {
      auto condition = scalar(node);
      for (auto operand : n.caseOperands) {
        if (!condition.empty())
          condition += ", ";
        condition += scalar(model.nodes.at(operand));
      }
      line("WHEN " + condition + " THEN");
      caseBody(n.children);
      break;
    }
    case ProceduralKind::ExceptionHandler: {
      std::string condition;
      for (const auto &item : n.conditions) {
        if (!condition.empty()) condition += " OR ";
        condition += exceptionCondition(item);
      }
      line("WHEN " + condition + " THEN");
      caseBody(n.children);
      break;
    }
    case ProceduralKind::MySqlCondition:
      if (!mysql() || n.conditionName.empty() || n.conditions.size() != 1 ||
          (n.conditions.front().kind != ExceptionConditionKind::SqlState &&
           n.conditions.front().kind != ExceptionConditionKind::MySqlErrorCode))
        fail(n.origin, "invalid MySQL condition declaration");
      line("DECLARE " + quote(n.conditionName) + " CONDITION FOR " + exceptionCondition(n.conditions.front()) + ";");
      break;
    case ProceduralKind::CursorDeclare:
    case ProceduralKind::CursorOpen:
    case ProceduralKind::CursorFetch:
    case ProceduralKind::CursorClose:
    case ProceduralKind::CursorMove: {
      if (n.cursor && (n.cursor->variable ||
          (n.kind == ProceduralKind::CursorDeclare && pg())) && pg()) {
        postgresCursor(node);
        break;
      }
      if (n.cursor && n.cursor->variable && oracle()) {
        const auto id = n.cursor->variable;
        const auto &symbol = ast().symbols.at(id);
        bool shadowed = false;
        for (auto scope = n.scope; scope && scope != symbol.scope; scope = ast().scopes.at(scope).parent)
          for (auto other : ast().scopes.at(scope).symbols)
            if (names.localNames.at(other).name == names.localNames.at(id).name) shadowed = true;
        const auto cursor = variable(id, shadowed);
        if (n.kind == ProceduralKind::CursorOpen) {
          if (n.oracleDynamicSql) {
            line(oracleDynamicCommand(node, "OPEN " + cursor + " FOR ") + ";");
          } else {
            auto sql = generateSql(node.code, targetProfile(), names);
            if (!sql.ok()) throw EmitFailure{sql.diagnostics.front()};
            line("OPEN " + cursor + " FOR " + sql.sql);
          }
        } else if (n.kind == ProceduralKind::CursorFetch) {
          oracleFetch(n, cursor);
        } else if (n.kind == ProceduralKind::CursorClose) {
          line("CLOSE " + cursor + ";");
        } else {
          fail(n.origin, "invalid Oracle cursor-variable operation");
        }
        break;
      }
      if ((!mysql() && !oracle()) || (oracle() && ast().dialect != Dialect::Oracle) ||
          (ast().dialect == Dialect::Oracle && !oracle()) ||
          !n.cursor || !n.cursor->cursor || n.cursor->cursor >= ast().cursors.size())
        fail(n.origin, "invalid cursor reference in the routine model");
      const auto cursor = quote(ast().cursors[n.cursor->cursor].name);
      if (n.kind == ProceduralKind::CursorDeclare) {
        auto query = generateSql(node.code, targetProfile(), names);
        if (!query.ok()) throw EmitFailure{query.diagnostics.front()};
        if (mysql()) {
          line("DECLARE " + cursor + " CURSOR FOR " + query.sql);
        } else {
          const auto &definition = ast().cursors.at(n.cursor->cursor);
          std::string heading = "CURSOR " + cursor;
          std::string separator = "(";
          for (const auto &formal : definition.parameters) {
            const auto &parameter = ast().symbols.at(formal.symbol);
            heading += separator + variable(formal.symbol, false) + " IN " +
                       type(parameter.type, parameter.typeSource);
            if (formal.initializer) heading += " DEFAULT " + scalar(model.nodes.at(formal.initializer));
            separator = ", ";
          }
          if (!definition.parameters.empty()) heading += ")";
          line(heading + " IS " + query.sql);
        }
      } else if (n.kind == ProceduralKind::CursorFetch && oracle()) {
        oracleFetch(n, cursor);
      } else if (n.kind == ProceduralKind::CursorFetch) {
        if (n.cursor->targets.empty()) fail(n.origin, "FETCH requires target variables");
        std::string text = "FETCH " + cursor + " INTO ";
        for (std::size_t i = 0; i < n.cursor->targets.size(); ++i) {
          if (i) text += ", ";
          const auto name = variable(n.cursor->targets[i], false);
          if (name.size() > options.generation.maxBytes ||
              text.size() > options.generation.maxBytes - name.size())
            fail(n.origin, "FETCH target list exceeds the SQL byte limit");
          text += name;
        }
        line(text + ";");
      } else if (n.kind == ProceduralKind::CursorOpen) {
        line("OPEN " + cursorCall(*n.cursor) + ";");
      } else {
        line("CLOSE " + cursor + ";");
      }
      break;
    }
    case ProceduralKind::MySqlHandler: {
      if (!mysql() || !n.mysqlHandlerMode || n.conditions.empty() || n.children.size() != 1)
        fail(n.origin, "invalid MySQL handler declaration");
      std::string text = *n.mysqlHandlerMode == MySqlHandlerMode::Continue
          ? "DECLARE CONTINUE HANDLER FOR " : "DECLARE EXIT HANDLER FOR ";
      for (std::size_t i = 0; i < n.conditions.size(); ++i) {
        if (i) text += ", ";
        const auto condition = exceptionCondition(n.conditions[i]);
        if (condition.size() > options.generation.maxBytes || text.size() > options.generation.maxBytes - condition.size())
          fail(n.origin, "MySQL handler declaration exceeds the SQL byte limit");
        text += condition;
      }
      line(text);
      ++indent;
      emit(n.children.front());
      --indent;
      break;
    }
    case ProceduralKind::MySqlSignal:
    case ProceduralKind::MySqlResignal: {
      const bool resignal=n.kind==ProceduralKind::MySqlResignal;
      if (!mysql() || n.conditions.size()>1 || (!resignal && n.conditions.empty()))
        fail(n.origin,"invalid MySQL SIGNAL statement");
      std::string text=resignal?"RESIGNAL":"SIGNAL";
      if (!n.conditions.empty()) text+=" "+exceptionCondition(n.conditions.front());
      for (std::size_t i=0;i<n.children.size();++i) {
        const auto &item=model.nodes.at(n.children[i]);
        const auto *field=item.syntax.mysqlSignalField?mysqlDiagnosticInfo(*item.syntax.mysqlSignalField):nullptr;
        if (item.syntax.kind!=ProceduralKind::MySqlSignalValue || !field ||
            field->use!=MySqlDiagnosticUse::SignalAndCondition || item.code.roots.empty())
          fail(item.syntax.origin,"invalid MySQL SIGNAL condition field");
        const auto value=scalar(item);
        if (value.size()>options.generation.maxBytes ||
            text.size()>options.generation.maxBytes-value.size())
          fail(item.syntax.origin,"MySQL SIGNAL exceeds the SQL byte limit");
        text+=std::string(i?", ":" SET ")+field->spelling+" = "+value;
      }
      line(text+";");
      break;
    }
    case ProceduralKind::MySqlSignalValue:
      fail(n.origin,"SIGNAL field used outside a SIGNAL statement");
    case ProceduralKind::MySqlGetDiagnostics: {
      if (!mysql() || !n.mysqlDiagnostics || n.mysqlDiagnostics->targets.empty() ||
          (n.mysqlDiagnostics->stacked && target==Dialect::MariaDB))
        fail(n.origin,"invalid MySQL GET DIAGNOSTICS form");
      const auto &read=*n.mysqlDiagnostics;
      std::string text=read.stacked?"GET STACKED DIAGNOSTICS ":"GET DIAGNOSTICS ";
      const bool condition=!node.code.roots.empty();
      if (condition) text+="CONDITION "+scalar(node)+" ";
      for (std::size_t i=0;i<read.targets.size();++i) {
        const auto &item=read.targets[i];
        const auto *field=mysqlDiagnosticInfo(item.field);
        if (!field || !field->readable(target,condition))
          fail(item.origin,"diagnostic field does not match the target form");
        std::string destination;
        if (const auto *symbol=std::get_if<ProceduralSymbolId>(&item.destination))
          destination=variable(*symbol,false);
        else {
          destination=std::get<std::string>(item.destination);
          if (!isCanonicalMySqlUserVariable(destination))
            fail(item.origin,"invalid MySQL diagnostic user variable");
        }
        if (i) text+=", ";
        if (destination.size()>options.generation.maxBytes ||
            text.size()>options.generation.maxBytes-destination.size())
          fail(item.origin,"MySQL diagnostics output exceeds the SQL byte limit");
        text+=destination+" = "+field->spelling;
      }
      line(text+";");
      break;
    }
    case ProceduralKind::MySqlSessionAssignment: {
      line("SET " + assignmentDestination(n) + " = " + scalar(node) + ";");
      break;
    }
    case ProceduralKind::PostgresRaise: {
      if (!pg() || ast().dialect != target || !n.pgRaise)
        fail(n.origin, "RAISE requires PostgreSQL severity and error diagnostics");
      const auto &raise = *n.pgRaise;
      std::string text = "RAISE";
      if (raise.level) text += " " + std::string(postgresRaiseLevels[static_cast<std::size_t>(*raise.level)]);
      if (raise.format) {
        text += " " + postgresMessageLiteral(*raise.format);
        for (const auto id : raise.arguments) text += ", " + postgresSelectTail(model.nodes.at(id));
      } else if (raise.condition) {
        const auto &condition = *raise.condition;
        if (condition.kind == ExceptionConditionKind::SqlState)
          text += " SQLSTATE " + postgresMessageLiteral(condition.sqlState);
        else text += " " + quote(condition.name.at(0));
      }
      std::string separator = " USING ";
      for (const auto &[option, id] : raise.options) {
        text += separator + std::string(postgresRaiseOptions[static_cast<std::size_t>(option)]) + " = " +
                postgresSelectTail(model.nodes.at(id));
        separator = ", ";
      }
      line(text + ";");
      break;
    }
    case ProceduralKind::PostgresAssert: {
      if (!pg() || ast().dialect != target || n.children.size() > 1)
        fail(n.origin, "ASSERT requires PostgreSQL assertion behavior");
      auto text = "ASSERT " + postgresSelectTail(node);
      if (!n.children.empty()) text += ", " + postgresSelectTail(model.nodes.at(n.children.front()));
      line(text + ";");
      break;
    }
    case ProceduralKind::PostgresDiagnosticValue:
      fail(n.origin, "diagnostic expression is emitted by its enclosing PostgreSQL statement");
    case ProceduralKind::Rethrow:
      if (mssql()) sqlServerThrow("THROW");
      else line("RAISE;");
      break;
    case ProceduralKind::TsqlTryCatch:
      line("BEGIN TRY");
      ++indent;
      children(n.children);
      --indent;
      line("END TRY");
      line("BEGIN CATCH");
      ++indent;
      children(n.otherwise);
      --indent;
      line("END CATCH;");
      break;
    case ProceduralKind::TsqlThrow: {
      if (!n.throwArguments) fail(n.origin, "THROW arguments are missing");
      std::string statement = "THROW ";
      const auto &args = *n.throwArguments;
      for (std::size_t i = 0; i < args.size(); ++i) {
        if (i) statement += ", ";
        const auto &arg = args[i];
        if (const auto symbol = std::get_if<ProceduralSymbolId>(&arg.value))
          statement += variable(*symbol);
        else if (const auto integer = std::get_if<std::int64_t>(&arg.value))
          statement += std::to_string(*integer);
        else {
          if (arg.unicode) statement += 'N';
          statement += '\'';
          for (char c : std::get<std::string>(arg.value)) {
            if (c == '\'') statement += '\'';
            statement += c;
          }
          statement += '\'';
        }
      }
      sqlServerThrow(statement);
      break;
    }
    case ProceduralKind::GetDiagnostics: {
      if (!n.pgDiagnostics || n.pgDiagnostics->targets.empty())
        fail(n.origin, "invalid GET DIAGNOSTICS statement");
      const auto &read = *n.pgDiagnostics;
      std::string statement = read.area == PgDiagnosticArea::Stacked
          ? "GET STACKED DIAGNOSTICS " : "GET DIAGNOSTICS ";
      for (std::size_t i = 0; i < read.targets.size(); ++i) {
        const auto &target = read.targets[i];
        const auto field = std::find_if(std::begin(pgDiagnosticFields), std::end(pgDiagnosticFields),
            [&](const auto &item) { return item.id == target.field; });
        if (field == std::end(pgDiagnosticFields) || !field->available(read.area))
          fail(target.origin, "invalid GET DIAGNOSTICS field");
        if (i) statement += ", ";
        statement += variable(target.symbol) + " = " + field->spelling;
      }
      line(statement + ";");
      break;
    }
    case ProceduralKind::CaseOperand:
      fail(n.origin, "CASE operand cannot be emitted as a statement");
      break;
    case ProceduralKind::EventScheduleExpression:
      fail(n.origin, "a schedule expression is emitted by its enclosing event");
    case ProceduralKind::CursorExpression:
      fail(n.origin, "cursor argument is emitted by the enclosing cursor operation");
    case ProceduralKind::OracleCollectionIndex:
    case ProceduralKind::OracleAssignmentTarget:
      fail(n.origin, "collection index is emitted by the enclosing assignment");
    case ProceduralKind::RangeBound:
    case ProceduralKind::RangeStep:
    case ProceduralKind::RangePredicate:
    case ProceduralKind::IterationValue:
    case ProceduralKind::IterationCollection:
    case ProceduralKind::OracleForallSource:
      fail(n.origin, "FOR range bound cannot be emitted as a statement");
      break;
    case ProceduralKind::QueryForSource:
      fail(n.origin, "a query loop source is emitted by its enclosing FOR statement");
    case ProceduralKind::QueryFor: {
      if ((!pg() && !oracle()) || ast().dialect != target || !n.queryFor)
        fail(n.origin, "query FOR requires the source dialect's row-iteration semantics");
      const auto &loop = *n.queryFor;
      const auto &source = model.nodes.at(loop.source);
      const auto query = queryForSource(source);
      std::string header = loopPrefix(n.loop) + "FOR ";
      std::string separator;
      for (const auto &destination : loop.targets) {
        header += separator + dynamicTarget(destination);
        separator = ", ";
      }
      line(header + " IN " + query + " LOOP");
      ++indent;
      children(n.children);
      --indent;
      line("END LOOP;");
      break;
    }
    case ProceduralKind::ArrayForSource:
      fail(n.origin, "an array loop source is emitted by its enclosing FOREACH statement");
    case ProceduralKind::ArrayFor: {
      if (!pg() || ast().dialect != target || !n.arrayForSource)
        fail(n.origin, "FOREACH array iteration requires PostgreSQL PL/pgSQL semantics");
      const auto &source = model.nodes.at(n.arrayForSource);
      if (!source.syntax.arrayFor) fail(n.origin, "missing FOREACH iterator");
      const auto &loop = *source.syntax.arrayFor;
      std::string header = loopPrefix(n.loop) + "FOREACH ";
      for (std::size_t i = 0; i < loop.targets.size(); ++i) {
        if (i) header += ", ";
        header += dynamicTarget(loop.targets[i]);
      }
      if (loop.slice) header += " SLICE " + std::to_string(*loop.slice);
      line(header + " IN ARRAY " + postgresSelectTail(source) + " LOOP");
      ++indent;
      children(n.children);
      --indent;
      line("END LOOP;");
      break;
    }
    case ProceduralKind::NumericFor: {
      if ((!pg() && !oracle()) || n.iterationControls.empty())
        fail(n.origin, "invalid FOR iteration controls");
      auto header = loopPrefix(n.loop) + "FOR ";
      const auto iterand = [&](ProceduralSymbolId id, bool explicitType) {
        const auto &symbol = ast().symbols.at(id);
        header += variable(id, false);
        if (symbol.oracleIterandMutable)
          header += *symbol.oracleIterandMutable ? " MUTABLE" : " IMMUTABLE";
        if (explicitType) header += " " + type(symbol.type, symbol.typeSource, symbol.typeSourceFields, symbol.typeCursor);
      };
      iterand(n.target, n.explicitIterandType);
      if (n.secondaryIterand) {
        header += ", ";
        iterand(n.secondaryIterand->symbol, n.secondaryIterand->explicitType);
      }
      header += " IN ";
      bool comma = false;
      for (const auto &control : n.iterationControls) {
        if (!control.first || (control.kind == ForIterationKind::Range && !control.upper))
          fail(n.origin, "missing FOR iteration expression", DiagnosticCode::InvalidQueryShape);
        if (comma) header += ", ";
        comma = true;
        if (control.reverse) header += "REVERSE ";
        if (control.kind == ForIterationKind::RepeatExpression) header += "REPEAT ";
        if (const auto clause = forCollectionClause(control.kind); !clause.empty()) {
          header += clause;
          header += " ";
        }
        const auto &source = model.nodes.at(control.first);
        header += source.syntax.oracleCursorIteration ? queryForSource(source) : scalar(source);
        if (control.kind == ForIterationKind::Range)
          header += " .. " + scalar(model.nodes.at(control.upper));
        if (control.step) header += " BY " + scalar(model.nodes.at(control.step));
        if (control.stoppingPredicate) header += " WHILE " + scalar(model.nodes.at(control.stoppingPredicate));
        if (control.skippingPredicate) header += " WHEN " + scalar(model.nodes.at(control.skippingPredicate));
      }
      line(header + " LOOP");
      ++indent;
      children(n.children);
      --indent;
      line("END LOOP;");
      break;
    }
    case ProceduralKind::OracleForall: {
      const auto &bulk = *n.oracleForall;
      std::string header = loopPrefix(n.loop) + "FORALL " + variable(n.target, false) + " IN ";
      const auto expression = [&](auto id) { return scalar(model.nodes.at(id)); };
      if (bulk.kind == OracleForallKind::Range) {
        header += expression(bulk.lower) + " .. " + expression(bulk.upper);
      } else {
        header += bulk.kind == OracleForallKind::Indices ? "INDICES OF " : "VALUES OF ";
        header += expression(bulk.collection);
        if (bulk.lower) header += " BETWEEN " + expression(bulk.lower) + " AND " + expression(bulk.upper);
      }
      if (bulk.saveExceptions) header += " SAVE EXCEPTIONS";
      line(header);
      ++indent;
      children(n.children);
      --indent;
      break;
    }
    case ProceduralKind::While:
      line(loopPrefix(n.loop) + "WHILE " + scalar(node) +
           (mssql()   ? ""
            : mysql() ? " DO"
                      : " LOOP"));
      if (mssql())
        line("BEGIN");
      ++indent;
      children(n.children);
      --indent;
      line(mssql() ? "END" : mysql() ? "END WHILE;" : "END LOOP;");
      break;
    case ProceduralKind::Repeat:
      line(loopPrefix(n.loop) + (mysql() ? "REPEAT" : "LOOP"));
      ++indent;
      children(n.children);
      if (!mysql()) line("EXIT WHEN " + scalar(node) + ";");
      --indent;
      if (mysql()) line("UNTIL " + scalar(node));
      line(mysql() ? "END REPEAT;" : "END LOOP;");
      break;
    case ProceduralKind::Loop: {
      const bool repeat = repeatLoops.count(n.loop);
      line(loopPrefix(n.loop) + (repeat ? "REPEAT" : "LOOP"));
      ++indent;
      if (repeat) {
        for (std::size_t i = 0; i + 1 < n.children.size(); ++i) emit(n.children[i]);
      } else if (n.children.empty() && mysql()) {
        line("DO 0;");
      } else {
        children(n.children);
      }
      --indent;
      if (repeat) line("UNTIL " + scalar(model.nodes.at(n.children.back())));
      line(repeat ? "END REPEAT;" : "END LOOP;");
      break;
    }
    case ProceduralKind::Exit:
    case ProceduralKind::Continue: {
      const bool keepGoing = n.kind == ProceduralKind::Continue;
      const bool conditional = !node.code.empty();
      if (mssql()) {
        line(keepGoing ? "CONTINUE;" : "BREAK;");
        break;
      }
      if (n.blockTarget) {
        if (!mysql() || keepGoing || conditional || n.blockTarget>=ast().scopes.size() ||
            ast().scopes[n.blockTarget].label.empty() || ast().scopes[n.blockTarget].label!=n.loopLabel)
          fail(n.origin,"invalid MySQL block exit target");
        line("LEAVE "+quote(n.loopLabel)+";");
        break;
      }
      if (mysql()) {
        if (conditional) {
          line("IF " + scalar(node) + " THEN");
          ++indent;
        }
        line(std::string(keepGoing ? "ITERATE " : "LEAVE ") + loopLabel(n.loop) + ";");
        if (conditional) {
          --indent;
          line("END IF;");
        }
      } else {
        auto jump = std::string(keepGoing ? "CONTINUE" : "EXIT");
        if (!n.loopLabel.empty()) jump += " " + loopLabel(n.loop);
        if (conditional) jump += " WHEN " + scalar(node);
        line(jump + ";");
      }
      break;
    }
    }
  }

  void oraclePackage() {
    const auto &package = *ast().oraclePackageBody;
    std::string header = ast().action == RoutineDefinitionAction::CreateOrReplace ? "CREATE OR REPLACE " : "CREATE ";
    if (package.edition == PackageEdition::Editionable) header += "EDITIONABLE ";
    if (package.edition == PackageEdition::NonEditionable) header += "NONEDITIONABLE ";
    line(header + "PACKAGE BODY " + qualified(ast().name) + " AS");
    ++indent;
    for (const auto &entry : package.declarations) {
      if (const auto *id = std::get_if<std::uint32_t>(&entry)) {
        const auto &node = model.nodes.at(*id);
        if (node.syntax.kind == ProceduralKind::CursorDeclare ||
            node.syntax.kind == ProceduralKind::OracleRefCursorDeclaration ||
            node.syntax.kind == ProceduralKind::OracleRecordDeclaration ||
            node.syntax.kind == ProceduralKind::OracleCollectionDeclaration)
          emit(*id);
        else declaration(ast().symbols.at(node.syntax.target), &node);
      } else {
        const auto &member = std::get<OraclePackageMember>(entry);
        // Oracle compares package specification headings with definitions.
        // Keep the member's written type names, parameter modes, and defaults.
        line(member.heading + (member.body ? " AS" : ";"));
        if (!member.body) continue;
        line("BEGIN");
        ++indent;
        block(member.body, true);
        --indent;
        line("END " + quote(member.name) + ";");
      }
    }
    --indent;
    if (package.initialization) {
      const auto &initializer = ast().nodes.at(*package.initialization);
      line("BEGIN");
      ++indent;
      children(initializer.children);
      --indent;
      if (!initializer.handlers.empty()) {
        line("EXCEPTION");
        ++indent;
        children(initializer.handlers);
        --indent;
      }
    }
    line("END " + quote(ast().name.back()) + ";");
  }

  void postgresQuotedBody(std::string_view introducer, bool sql) {
    auto previous = std::exchange(output, {});
    if (sql) children(ast().nodes.at(ast().body).children);
    else {
      for (const auto &directive : ast().postgresDirectives) {
        const auto [key, value] = pgDirectiveSpelling(directive);
        line("#" + std::string(key) + " " + std::string(value));
      }
      block(ast().body, true);
    }
    auto body = std::exchange(output, std::move(previous));
    std::string tag = "$quesail$";
    for (std::size_t suffix = 1; body.find(tag) != std::string::npos; ++suffix) {
      if (options.generation.shouldStop && options.generation.shouldStop())
        throw EmitFailure{{DiagnosticCode::Stopped, ast().origin, "routine generation cancelled"}};
      tag = "$quesail" + std::to_string(suffix) + "$";
    }
    line(std::string(introducer) + " " + tag);
    append(body);
    line(tag + ";");
  }

  std::string mySqlDefiner() const {
    if (!ast().definer) return {};
    const auto &owner = *ast().definer;
    if (owner.currentUser) return "DEFINER = CURRENT_USER ";
    auto clause = "DEFINER = " + quote(owner.user);
    if (!owner.host.empty()) clause += "@" + quote(owner.host);
    return clause + " ";
  }
  void mySqlTrigger() {
    const auto &definition = *ast().mySqlTrigger;
    const auto &trigger = definition.header;
    std::string header = ast().action == RoutineDefinitionAction::CreateOrReplace ? "CREATE OR REPLACE " : "CREATE ";
    header += definition.currentRole ? "DEFINER = CURRENT_ROLE " : mySqlDefiner();
    header += "TRIGGER ";
    if (trigger.ifGuard) header += "IF NOT EXISTS ";
    header += qualified(trigger.name) + " " + triggerTimingName(trigger.timing) + " " + triggerEventName(trigger.event);
    for (const auto event : trigger.additionalEvents) header += " OR " + std::string(triggerEventName(event));
    for (std::size_t i = 0; i < trigger.updateColumns.size(); ++i)
      header += std::string(i ? ", " : " OF ") + quote(trigger.updateColumns[i]);
    header += " ON " + qualified(trigger.target) + " FOR EACH ROW";
    if (trigger.relativeTrigger)
      header += (trigger.order == TriggerOrder::Follows ? " FOLLOWS " : " PRECEDES ") +
          quote(*trigger.relativeTrigger);
    line(header);
    if (trigger.compound) block(ast().body, true);
    else children(ast().nodes.at(ast().body).children);
  }
  void mysqlEvent() {
    const auto &event = *ast().mysqlEvent;
    auto header = std::string(ast().action == RoutineDefinitionAction::Alter ? "ALTER "
        : ast().action == RoutineDefinitionAction::CreateOrReplace ? "CREATE OR REPLACE " : "CREATE ");
    if (event.currentRole) header += "DEFINER = CURRENT_ROLE ";
    header += mySqlDefiner();
    header += "EVENT ";
    if (ast().ifNotExists) header += "IF NOT EXISTS ";
    header += qualified(ast().name);
    if (event.schedule) {
      const auto &schedule = *event.schedule;
      const auto value = [&](std::uint32_t id) { return scalar(model.nodes.at(id)); };
      if (schedule.at) {
        header += " ON SCHEDULE AT " + value(schedule.at);
      } else {
        header += " ON SCHEDULE EVERY " + value(schedule.every) + " " + intervalUnitName(schedule.unit);
        if (schedule.starts) header += " STARTS " + value(schedule.starts);
        if (schedule.ends) header += " ENDS " + value(schedule.ends);
      }
    }
    if (event.preserve) header += *event.preserve ? " ON COMPLETION PRESERVE" : " ON COMPLETION NOT PRESERVE";
    if (!event.renameTo.empty()) header += " RENAME TO " + qualified(event.renameTo);
    if (event.status) {
      switch (*event.status) {
      case MySqlEventStatus::Enabled: header += " ENABLE"; break;
      case MySqlEventStatus::Disabled: header += " DISABLE"; break;
      case MySqlEventStatus::DisabledOnReplica: header += " DISABLE ON REPLICA"; break;
      case MySqlEventStatus::DisabledOnSlave: header += " DISABLE ON SLAVE"; break;
      }
    }
    if (ast().comment) header += " COMMENT " + commentLiteral(*ast().comment);
    if (ast().body) {
      line(header + " DO");
      if (event.compoundBody) block(ast().body, true);
      else children(ast().nodes.at(ast().body).children);
    } else {
      line(header + ";");
    }
  }
  void damengTrigger() {
    const auto &trigger = *ast().damengTrigger;
    std::string header = ast().action == RoutineDefinitionAction::CreateOrReplace
        ? "CREATE OR REPLACE TRIGGER " : "CREATE TRIGGER ";
    header += qualified(ast().name);
    if (ast().damengEncryption) header += " WITH ENCRYPTION";
    line(header);
    header = triggerTimingName(trigger.timing);
    for (std::size_t i = 0; i < trigger.events.size(); ++i) {
      const auto event = trigger.events[i];
      header += i ? " OR " : " ";
      header += triggerEventName(event);
      if (event == TriggerEvent::Update && !trigger.updateColumns.empty()) {
        header += " OF ";
        for (std::size_t field = 0; field < trigger.updateColumns.size(); ++field) {
          if (field) header += ", ";
          header += quote(trigger.updateColumns[field].name);
        }
      }
    }
    line(header + " ON " + qualified(trigger.relation));
    if (trigger.oldAlias || trigger.newAlias) {
      header = "REFERENCING";
      const auto alias = [&](std::string_view kind, const std::optional<std::string> &name) {
        if (!name) return;
        if (!damengTriggerAliasToken(*name))
          fail(trigger.relationOrigin, "invalid Dameng trigger row alias", DiagnosticCode::InvalidQueryShape);
        header += " " + std::string(kind) + " AS " + *name;
      };
      alias("OLD", trigger.oldAlias);
      alias("NEW", trigger.newAlias);
      line(header);
    }
    if (trigger.eachRow) line(*trigger.eachRow ? "FOR EACH ROW" : "FOR EACH STATEMENT");
    if (trigger.condition) line("WHEN (" + scalar(model.nodes.at(trigger.condition)) + ")");
    line("BEGIN");
    ++indent;
    block(ast().body, true);
    --indent;
    line("END;");
  }

public:
  RoutineEmitter(const RoutineModel &m, Dialect d, ConversionOptions o)
      : model(m), target(d), options(std::move(o)) {}
  GeneratedSql run() {
    GeneratedSql result;
    try {
      validateAndLower();
      if (firebird()) {
        firebirdRoutine();
        result.sql = std::move(output);
        return result;
      }
      if (ast().mysqlEvent) {
        mysqlEvent();
        result.sql = std::move(output);
        return result;
      }
      if (ast().mySqlTrigger) {
        mySqlTrigger();
        result.sql = std::move(output);
        return result;
      }
      if (ast().damengTrigger) {
        damengTrigger();
        result.sql = std::move(output);
        return result;
      }
      if (ast().oraclePackageBody) {
        oraclePackage();
        result.sql = std::move(output);
        return result;
      }
      if (ast().anonymousBlock) {
        if (pg()) postgresQuotedBody("DO", false);
        else if (mssql())
          for (auto child : ast().nodes.at(ast().body).children) emit(child);
        else block(ast().body, true);
        result.sql = std::move(output);
        return result;
      }
      std::string header = "CREATE ";
      switch (ast().action) {
      case RoutineDefinitionAction::Create:
        break;
      case RoutineDefinitionAction::Recreate:
        fail(ast().origin, "RECREATE needs Firebird's native dependency policy");
      case RoutineDefinitionAction::CreateOrReplace:
        if (mssql() || mysql())
          fail(ast().origin, "target OR REPLACE routine behavior requires an explicit dependency policy");
        header += "OR REPLACE ";
        break;
      case RoutineDefinitionAction::CreateOrAlter:
      case RoutineDefinitionAction::Alter:
        if (!mssql() || ast().dialect != Dialect::SQLServer)
          fail(ast().origin, "T-SQL routine replacement requires an explicit target dependency policy");
        header = ast().action == RoutineDefinitionAction::Alter ? "ALTER " : "CREATE OR ALTER ";
        break;
      }
      if (ast().definer) {
        const auto &owner=*ast().definer;
        header+="DEFINER = ";
        header+=owner.currentUser?"CURRENT_USER ":quote(owner.user)+"@"+quote(owner.host)+" ";
      }
      header += ast().function ? "FUNCTION " : "PROCEDURE ";
      if (ast().ifNotExists) header += "IF NOT EXISTS ";
      auto routineName = ast().name;
      for (const auto &mapping : options.qualifiers)
        if (routineName.size() > mapping.source.size() &&
            std::equal(mapping.source.begin(), mapping.source.end(),
                       routineName.begin())) {
          std::vector<std::string> mapped = mapping.target;
          mapped.insert(mapped.end(),
                        routineName.begin() + mapping.source.size(),
                        routineName.end());
          routineName = std::move(mapped);
          break;
        }
      header += qualified(routineName);
      const bool parameterList = oracle() ? !ast().parameters.empty() : !mssql() || ast().function;
      if (ast().damengEncryption) header += " WITH ENCRYPTION";
      if (ast().damengCalculate) header += " FOR CALCULATE";
      if ((ast().damengEncryption || ast().damengCalculate) && parameterList) header += ' ';
      if (parameterList)
        header += '(';
      else if (mssql())
        header += ' ';
      for (std::size_t i = 0; i < ast().parameters.size(); ++i) {
        if (i)
          header += ", ";
        const auto id = ast().parameters[i];
        const auto &p = ast().symbols[id];
        if (pg() && p.postgresVariadic)
          header += "VARIADIC ";
        else if ((mysql() && !ast().function) || pg())
          header += (p.mode == ParameterMode::In    ? "IN "
                     : p.mode == ParameterMode::Out ? "OUT "
                                                    : "INOUT ");
        const bool named = !p.name.empty();
        if (named) header += variable(id, false);
        if (oracle())
          header += (p.mode == ParameterMode::In    ? " IN "
                     : p.mode == ParameterMode::Out ? " OUT "
                                                    : " IN OUT ");
        else if (named)
          header += ' ';
        header += p.mariaDbRowType ? mariaDbRowType(*p.mariaDbRowType) : type(p.type, p.typeSource);
        if (mssql() && p.sqlServerReadOnly)
          header += " READONLY";
        if (mssql() && p.mode != ParameterMode::In)
          header += " OUTPUT";
      }
      if (parameterList)
        header += ')';
      if (ast().function) {
        header += oracle() ? " RETURN " : " RETURNS ";
        if (!ast().postgresOutputColumns.empty()) {
          header += "TABLE (";
          bool comma = false;
          for (const auto &column : ast().postgresOutputColumns) {
            if (comma) header += ", ";
            comma = true;
            header += quote(column.name) + " " + type(column.type);
          }
          header += ')';
        } else {
          if (ast().postgresSetReturning) header += "SETOF ";
          header += ast().mariaDbRowResult ? mariaDbRowType(*ast().mariaDbRowResult) :
                                           type(ast().result, ast().resultTypeSource);
        }
      }
      line(header);
      if (pg()) {
        const auto body = ast().postgresBody;
        line(body == PostgresRoutineBody::PlPgSql ? "LANGUAGE plpgsql" : "LANGUAGE SQL");
        line(ast().securityDefiner ? "SECURITY DEFINER" : "SECURITY INVOKER");
        if (ast().function) line(ast().volatility);
        if (ast().postgresStrict) line(*ast().postgresStrict ? "STRICT" : "CALLED ON NULL INPUT");
        if (body == PostgresRoutineBody::SqlReturn) {
          emit(ast().body);
        } else if (body == PostgresRoutineBody::SqlAtomic) {
          line("BEGIN ATOMIC");
          ++indent;
          children(ast().nodes.at(ast().body).children);
          --indent;
          line("END;");
        } else {
          postgresQuotedBody("AS", body == PostgresRoutineBody::SqlString);
        }
      } else if (oracle()) {
        if (const auto &macro = ast().oracleSqlMacro) {
          line(std::string(oracleMacroSpelling(*macro)));
        } else {
          line(ast().securityDefiner ? "AUTHID DEFINER" : "AUTHID CURRENT_USER");
        }
        line("AS");
        line("BEGIN");
        ++indent;
        block(ast().body, true);
        --indent;
        line("END;");
      } else if (mssql()) {
        line("AS");
        block(ast().body, true);
      } else {
        if (ast().function)
          line(ast().deterministic ? "DETERMINISTIC" : "NOT DETERMINISTIC");
        switch (ast().dataAccess) {
        case RoutineDataAccess::Unspecified: break;
        case RoutineDataAccess::ContainsSql: line("CONTAINS SQL"); break;
        case RoutineDataAccess::NoSql: line("NO SQL"); break;
        case RoutineDataAccess::ReadsSqlData: line("READS SQL DATA"); break;
        case RoutineDataAccess::ModifiesSqlData: line("MODIFIES SQL DATA"); break;
        }
        line(ast().securityDefiner ? "SQL SECURITY DEFINER"
                                   : "SQL SECURITY INVOKER");
        if (ast().explicitLanguageSql) line("LANGUAGE SQL");
        if (ast().comment) line("COMMENT " + commentLiteral(*ast().comment));
        block(ast().body, true);
      }
      result.sql = std::move(output);
    } catch (const EmitFailure &failure) {
      result.diagnostics.push_back(failure.diagnostic);
    } catch (const std::exception &error) {
      result.diagnostics.push_back({DiagnosticCode::InvalidQueryShape,
                                    model.syntax.origin, error.what()});
    }
    return result;
  }
};
} // namespace
GeneratedSql emitRoutine(const RoutineModel &model, Dialect target,
                         const ConversionOptions &options) {
  return RoutineEmitter(model, target, options).run();
}
} // namespace quesail::sql::compiler
