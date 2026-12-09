#pragma once
#include "../parser.hpp"

namespace quesail::sql::compiler {
class MySQLParser : public Parser {
public:
  using Parser::Parser;

protected:
  bool privilegeStatementAhead() const override;
  Statement privilegeStatement() override;
  Statement inspectionStatement() override;
  Statement triggerStatement() override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &) override;
  RowLockSyntax rowLockPrefix(bool forShare, bool tableTargets);
  bool fullJoin() const override { return false; }
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const override;
  bool contextualIdentifier(std::string_view word) const override { return word=="QUICK"; }
};
class VitessParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  bool specializedSelect(SelectStatement &) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int) override;
  bool dialectInsertValues(Statement &) override;
  bool listBindAhead(std::size_t offset = 0) const;
  ExprId listBind();
  Statement useTarget();
  Statement alterVSchema();
  std::optional<Statement> vitessShow();
  Statement vitessExplain();
  QualifiedName vSchemaObject();
  void vindexOptions(VitessVSchemaSyntax &);
};
class MySqlNdbParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  MySqlNdbStorageSelection storageMedium(bool column);
  std::optional<Statement> dialectStatement() override;
  std::uint64_t storageParameter(bool size);
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectTableOption(DdlSyntax &) override;
  void finishDialectStatement(Statement &) override;
};
class GoldenDbParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool takeGlobalIndexPrefix(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
};
class ManticoreParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  Statement inspectionStatement() override;
  void queryTail(SelectStatement &) override;
};
class SingleStoreParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool allowsGlobalTemporaryTables() const override { return true; }
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  BasicSingleStoreKey<NamePart> distributionKey(bool shard, std::size_t begin);
};
class TdSqlParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class PolarDbXParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool takeGlobalIndexPrefix(DdlSyntax &) override;
  bool customInlineIndexAhead(std::size_t offset) const override;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &) override;
  void customIndexTail(DdlSyntax &) override;
  std::shared_ptr<const BasicPolarDbXIndex<NamePart>> indexTail(PolarDbXIndexKind, SourceRange, bool temporary);
  std::optional<PolarDbXIndexKind> indexKind(std::size_t offset) const;
  bool databaseOption(DdlSyntax &);
  BasicDrdsLayout<NamePart> drdsPartition();
  BasicDrdsPartitionRule<NamePart> partitionRule(bool database);
};
class DoltParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  void lockingRead(SelectStatement &) override;
  void tableRevision(TableSource &, bool readable) override;
};
class PostgreSQLParser : public Parser {
public:
  using Parser::Parser;

protected:
  std::optional<Statement> dialectStatement() override;
  std::pair<std::string, int> binaryOperator() const override;
  DmlGrammar dmlGrammar() const override;
  void lockingRead(SelectStatement &) override;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  bool typeNameToken() const override;
  bool bareProjectionAliasToken() const override;

private:
  Statement searchPathStatement();
  Statement notificationStatement();
  PgSettingValue runtimeSettingValue(bool timeZone);
  bool privilegeStatementAhead() const override;
  Statement privilegeStatement() override;
  Statement vacuumStatement() override;
  Statement postgresMaintenanceStatement() override;
  Statement postgresPublicationStatement() override;
  void publicationMembers(PgPublicationSyntax &, bool allowAll);
  void publicationTableList(std::vector<PgPublicationSyntax::Member> &, bool excluded, bool removing);
  PgPublicationOptions publicationOptions();
  BasicPgRoleReference<NamePart> replicationOwner();
  Statement postgresSubscriptionStatement() override;
  void subscriptionPublications(PgSubscriptionSyntax &);
  void subscriptionSettings(PgSubscriptionSyntax &);
  Statement repackStatement();
  Statement reindexStatement();
  Statement walWaitStatement();
  bool maintenanceBoolean();
  std::string maintenanceOptionName();
  Token maintenanceValue();
  void maintenanceError(SourceRange, std::string);
  Statement copyStatement() override;
  Statement triggerStatement() override;
  int optionInteger(int max);
  bool optionBoolean();
  ExprId paginationValue(bool restricted=false);
  bool paginationPrimary(std::size_t begin,ExprId) const;
  bool nameToken() const override;
  bool functionNameToken() const override;
  ExprId postfix(ExprId) override;
  DdlGrammar ddlGrammar() const override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  bool nullOrdering() const override { return true; }
  int precedence(std::string_view op) const override;
};
class CouchbaseSqlParser final : public Parser {
public:
  using Parser::Parser;

private:
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  TableSource keyspace(NameCompletionKind, bool allowAlias = true);
  std::optional<NamePart> namespaceName(bool systemAllowed);
  Statement namespaceDdl();
  void requireStaticOption(ExprId);
  void useKeyspaceHint(TableSource &);
  CouchbaseIndexEngine indexEngine();
  Statement indexDdl();
  void createIndexKeys(Statement &);
  void buildIndexList(DdlSyntax &);
  std::optional<TableSource> dialectLateralJoin() override;
  bool fullJoin() const override { return false; }
  bool nullOrdering() const override { return true; }
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  ExprId dialectPredicate(ExprId, int precedence) override;
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view) const override;
  void selectPrefix(SelectStatement &) override;
  void selectAfterProjections(SelectStatement &, bool) override;
  void afterSelectFrom(SelectStatement &) override;
  bool dialectGroupingClause(SelectStatement &) override;
  void beforeSelectHaving(SelectStatement &) override;
  void bindings(SelectStatement &, CouchbaseBindingKind);
  std::optional<Statement> dialectStatement() override;
  Statement insertDocuments();
  Statement modifyDocuments(bool update);
  void documentUpdateTerms(Statement &, bool set);
  void documentUpdateFor(Statement &, CouchbaseUpdateTerm &);
  ExprId updatePath();
  ExprId expirationPath();
  void returningDocuments(Statement &);
  std::optional<CouchbaseProjectionMode> projectionMode();
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};

class AuroraDsqlParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool createDialectNamespace(DdlSyntax &) override;
  void lockingRead(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
  void columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void sequenceOptions(DdlSyntax &, bool alter) override;
  bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void parseSequenceOptions(BasicAuroraDsqlSequence<QualifiedName> &, SequenceOptions &, bool alter, bool identity);
  void alterDialectPrefix(DdlSyntax &) override;
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &) override;
  bool alterColumnTypeOption(BasicAlterAction<NamePart, QualifiedName> &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  AuroraDsqlColumnStorage columnStorageMode();
  std::optional<Statement> dialectStatement() override;
  void finishDialectStatement(Statement &) override;
};
class YellowbrickParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool bareProjectionAliasToken() const override;
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  bool ctasColumnListAhead() const;
  void onCommit(DdlSyntax &);
  void tableLayout(BasicYellowbrickLayout<NamePart> &);
  void tablePartitions(BasicYellowbrickLayout<NamePart> &);
};
class DuckDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::pair<std::string, int> binaryOperator() const override;
};
class TimescaleDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  void materializedViewOptions(DdlSyntax &) override;
};
class FireboltParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool typeNameToken() const override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  bool customAliasBoundary() const override;
  void primaryIndex(BasicFireboltTable<NamePart> &, FireboltPrimaryIndexAction);
  void tableLayout(DdlSyntax &);
  ExprId storageParameter();
};
class CubridParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void selectAfterBody(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &) override;
  void lockingRead(SelectStatement &) override;
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void collectionType(BasicTypeSpec<QualifiedName> &, StructuredTypeKind);
  void indexHints(Statement &);
  ExprId limitExpression(int precedence = 0, std::size_t nesting = 0);
  void limitClause(RowLimit &, bool allowOffset);
  void orderFilter(Statement &);
  void serialOptions(DdlSyntax &, bool alter);
  void validateDialectStatement(const Statement &) override;
};
class KsqlDbParser final : public Parser {
public:
  using Parser::Parser;

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void selectBeforeQuantifier(SelectStatement &) override;
  bool contextualIdentifier(std::string_view) const override;
  bool customAliasBoundary() const override;
  void afterSelectFrom(SelectStatement &) override;
  void beforeSelectHaving(SelectStatement &) override;
  void beforeJoinCondition(Relation &) override;
  void queryTail(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
  std::string_view requiredFromMessage() const override { return "ksqlDB SELECT requires FROM"; }

private:
  Statement sourceStatement(bool drop);
  Statement alterSource();
  BasicColumnSpec<NamePart, QualifiedName> sourceColumn();
  std::vector<KsqlProperty> sourceProperties();
  KsqlDuration duration();
};

class SqlAnywhereParser : public Parser {
public:
  explicit SqlAnywhereParser(Compilation &);

protected:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void validateDialectStatement(const Statement &) override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void beforeStatementParsed() override;
  void afterStatementParsed(const Statement &) override;
  bool nameToken() const override;
  bool customAliasBoundary() const override;
  void selectPrefix(SelectStatement &) override;
  void dmlTop(Statement &) override;
  bool allowsGlobalTemporaryTables() const override { return true; }
  bool allowsCreateOrReplace(ObjectKind) const override;
  void createTableQueryTail(DdlSyntax &) override;
  ExprId paginationValue(std::size_t nesting = 0);
  ExprId paginationArithmetic(int precedence, std::size_t nesting);
  ExprId specializedValue() override;
  void cursorMode(Statement &);
  Statement sessionOption(std::size_t begin, bool temporary, bool option);
  Statement variable(SqlAnywhereVariableAction);
  Statement createVariable();
  bool quotedIdentifier_ = true;
  bool limitReserved_ = false, limitExcluded_ = false;
};
class SapIqParser final : public SqlAnywhereParser {
public:
  using SqlAnywhereParser::SqlAnywhereParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void queryTail(SelectStatement &) override;
  void dmlTop(Statement &) override {}
  void writeStatementTail(Statement &) override;
  void typePrefix(BasicTypeSpec<QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void validateDialectStatement(const Statement &) override;
};
class PinotParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  bool customAliasBoundary() const override;
  void queryTail(SelectStatement &) override;
  PinotQueryOption queryOption(bool legacy, bool tableOption = false);
  std::optional<Statement> tableCommand();
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool typeNameToken() const override;
  BasicColumnSpec<NamePart, QualifiedName> pinotColumn();
  PinotTableType pinotTableType();
  void requireTableDdlVersion() const;
};
class DruidParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool customAliasBoundary() const override;
  void pagination(SelectStatement &) override;
  Statement ingestionStatement();
  void validateDialectStatement(const Statement &) override;
  void partitionGranularity(DruidIngestion &);
};
class DrillParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(SelectStatement &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  ExprId postfix(ExprId) override;
  bool dialectRowSourceAhead() const override { return at("TABLE") && at("(", 1); }
  TableSource dialectRowSource() override;
  void inlineFileSchema(DrillFileRead &, const DrillFileRead::Option &);
  bool customAliasBoundary() const override;
};
class AlloyDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::pair<std::string, int> binaryOperator() const override;
};
class CrateDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool typeNameToken() const override;
  ExprId specializedValue() override;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  bool objectKeySetting(std::size_t) const;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  std::optional<std::string> analyzer();
  BasicCrateColumnPath<NamePart> columnPath();
  std::vector<BasicCrateColumnPath<NamePart>> keyColumns();
  void settings(DdlSyntax &, SourceRange start, bool reset);
};
class YdbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customInlineIndexAhead(std::size_t offset) const override;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &) override;
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &) override;
  void tableRevision(TableSource &, bool rowSource) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  void tableSettings(DdlSyntax &, SourceRange, bool reset);
  BasicYdbTtl<NamePart, QualifiedName> ttlPolicy();
  std::optional<NativeUpsertMode> nativeUpsertMode() const override;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
};
class MonetDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  ExprId postfix(ExprId) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  void createTableQueryTail(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
};
class HologresParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void tableProperties(DdlSyntax &, SourceRange);
};
class RedshiftParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  DmlGrammar dmlGrammar() const override;
  void validateDialectStatement(const Statement &) override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool customTableOption(DdlSyntax &) override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  void implicitRowSource(TableSource &, const std::unordered_set<std::string> &) override;
  void superSourceAlias(TableSource &, BasicRedshiftSuperSource<NamePart> &, bool);
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
};
class OpenTenBaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class DoltgresParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool sessionStatementAhead() const override;
  void tableRevision(TableSource &, bool readable) override;
  Statement inspectionStatement() override;
  DoltTableRevision revision();
};
class IvorySqlParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  Statement sessionStatement() override;
};
class GreenplumFamilyParser : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  using Storage = BasicMppTableStorage<NamePart, QualifiedName>;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customAliasBoundary() const override;
  void createTableQueryTail(DdlSyntax &) override;
  bool distribution(DdlSyntax &);
  bool ctasColumnListAhead() const;
  void storageOptions(Storage &);
  MppColumnEncoding columnEncoding();
  bool encodingOption(MppColumnEncoding &, std::string_view, const Token &);
};
class CloudberryParser final : public GreenplumFamilyParser {
public:
  using GreenplumFamilyParser::GreenplumFamilyParser;
};
class GreenplumParser final : public GreenplumFamilyParser {
public:
  using GreenplumFamilyParser::GreenplumFamilyParser;
};

class RisingWaveParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customAliasBoundary() const override;
  void materializedViewQueryTail(DdlSyntax &) override;
};
class MaterializeParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  void materializedViewOptions(DdlSyntax &) override;
  void materializedViewQueryTail(DdlSyntax &) override;
};
class KwDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool createDialectNamespace(DdlSyntax &) override;
  KwDbRetention retention();
};
class SpannerPostgresParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  DmlGrammar dmlGrammar() const override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void customIndexTail(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void ttl(DdlSyntax &, SpannerTtlAction, std::size_t begin);
};
class OpenGaussParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  DmlGrammar dmlGrammar() const override;
};
class VastbaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
};
class HighGoMySqlParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
};
class GBase8cParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void distribution(BasicMppTableLayout<NamePart> &);
  void distributionTarget(BasicMppTableLayout<NamePart> &);
  bool storageOption(DdlSyntax &);
};
class CockroachParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  DmlGrammar dmlGrammar() const override;
  bool historicalReadAhead() const override;
  void lockingRead(SelectStatement &) override;
  void historicalReadClause(SelectStatement &) override;
  bool setTransactionCharacteristicsAhead() const override;
  bool dialectTransactionCharacteristic(TransactionSyntax &) override;
  void noteTransactionOptions(const TransactionSyntax &) override;
  ExprId historicalTimestamp();
  bool dialectExplainAhead() const override;
  Statement dialectExplain() override;
};
class YugabyteParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool dialectExplainAhead() const override;
  Statement dialectExplain() override;
};
class H2Parser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  bool nameToken() const override;
  ExprId postfix(ExprId) override;
  void selectPrefix(SelectStatement &) override;
  void dmlTop(Statement &) override;
  void dialectTableHints() override;
  void pagination(SelectStatement &) override;
  ExprId limitValue() override;
  void lockingRead(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &) override;
  void isolationSuffix(Statement &);
  bool fullJoin() const override { return false; }
  bool nullOrdering() const override { return true; }
  ExprId specializedValue() override;
  std::optional<Statement> dialectStatement() override;
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &) override;
  bool customInlineIndexAhead(std::size_t) const override;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool allowsNumericTypeModifier(const BasicTypeSpec<QualifiedName> &, std::string_view) const override;
  std::pair<std::string, int> binaryOperator() const override;
};
class TrinoParser : public Parser {
public:
  using Parser::Parser;

protected:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::vector<BasicTrinoProperty<NamePart>> trinoProperties(bool parenthesized);
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;

private:
  Statement refreshMaterializedView() override;
  ExprId specializedValue() override;
  Statement inspectionStatement() override;
  bool dialectPreparedAhead() const override;
  Statement dialectPrepared() override;
  bool preparing_ = false;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool customWildcardProjection(Projection &, std::size_t) override;
  bool nameToken() const override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  bool dialectExplainAhead() const override { return at("EXPLAIN"); }
  Statement dialectExplain() override;
};
class AthenaParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  std::optional<Statement> dialectStatement() override;
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void validateDialectStatement(const Statement &) override;
  void tableDefinition(DdlSyntax &);
  Statement repairTable();
  std::vector<AthenaTextProperty> textProperties();
  Token hiveText();
  std::uint32_t tableCount();
  bool hiveTypeSyntax_ = false;
};
class PrestoSqlParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class WarehouseSqlParser : public Parser {
public:
  using Parser::Parser;

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void validateDialectStatement(const Statement &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  ExprId specializedValue() override;
  bool nullOrdering() const override { return true; }
};
class CqlParser final : public Parser {
public:
  using Parser::Parser;

private:
  bool nameToken() const override { return at("VALUE") || Parser::nameToken(); }
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  Statement indexStatement();
  NamePart keyspaceName(NameCompletionKind);
  CqlKeyspaceSpec keyspaceOptions(bool create);
  std::vector<CqlOptionEntry> keyspaceProperties();
  Token keyspaceScalar();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  std::string_view requiredFromMessage() const override { return "CQL SELECT requires one table"; }
  void writeStatementTail(Statement &) override;
  ExprId integerOperand(bool signedValue);
};
class FlinkParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
};
class SparkSqlParser : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  bool nameToken() const override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  void afterSelectFrom(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  std::shared_ptr<BasicSparkGenerator<QualifiedName>> readGenerator(SparkGeneratorSite, std::size_t begin);
  std::pair<std::string, int> binaryOperator() const override;
};
class TranswarpParser final : public SparkSqlParser {
public:
  using SparkSqlParser::SparkSqlParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
};
class GoogleSqlParser : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  bool nameToken() const override;
  void pagination(SelectStatement &) override;
  void tableRevision(TableSource &, bool) override;
  void selectPrefix(SelectStatement &) override;
protected:
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  void implicitRowSource(TableSource &, const std::unordered_set<std::string> &) override;
  void unnestOffset(BasicGoogleSqlUnnest<NamePart> &);
};
class SpannerGoogleSqlParser final : public GoogleSqlParser {
public:
  using GoogleSqlParser::GoogleSqlParser;

private:
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool allowsCreateOrReplace(ObjectKind kind) const override { return kind == ObjectKind::View; }
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) override;
  void rowDeletionPolicy(DdlSyntax &, SpannerTtlAction, std::size_t begin);
};
class SnowflakeParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override;
  void tableRevision(TableSource &, bool rowSource) override;
  void tableRevisionAfterAlias(TableSource &, bool rowSource) override;
  bool historicalReadAhead() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  SnowflakeTimeTravel timeTravel(bool clone);
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool contextualIdentifier(std::string_view word) const override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  std::optional<Statement> dialectStatement() override;
  void dynamicTableOptions(DdlSyntax &, BasicSnowflakeDynamicTable<NamePart> &, bool create);
};
class ImpalaParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
};
class DremioParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
};
class DatabendParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
  ExprId postfix(ExprId) override;
};
class KylinParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};
class HanaParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  std::string_view requiredFromMessage() const override { return "SAP HANA SELECT requires FROM"; }
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const override;
  void nativeUpsertTail(Statement &) override;
};
class PhoenixParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const override;
  void nativeUpsertTail(Statement &) override;
  void validateDialectStatement(const Statement &) override;
};
class InformixParser : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool nameToken() const override;
  bool validInformixDatabaseName(std::string_view) const;
  bool informixLocationAhead() const;
  BasicInformixRelationLocation<NamePart> informixLocation();
  ExprId specializedValue() override;
  void namedTableReference(TableSource &, bool, NameCompletionKind) override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void pagination(SelectStatement &) override;

protected:
  bool customTableOption(DdlSyntax &) override;
};
class GBase8aParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class GBase8sParser final : public InformixParser {
public:
  using InformixParser::InformixParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  void fragmentation(BasicGBase8sLayout<NamePart> &);
};
class VerticaParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
  ExprId postfix(ExprId) override;
  bool customAliasBoundary() const override;
  std::optional<Statement> dialectStatement() override;
  void projectionRange(BasicVerticaProjection<NamePart> &, bool includeOn);
  BasicVerticaProjection<NamePart>::Column projectionColumn(std::size_t group);
  void projectionKeywords(std::initializer_list<const char *>);
  bool projectionQuery_ = false;
};
class VoltDbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool nameToken() const override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  Statement streamStatement(bool drop);
  Statement partitionStatement();
  void partitionColumn(BasicVoltTable<NamePart> &);
  void tableDefinition(DdlSyntax &, bool stream);
  BasicVoltRoute<NamePart> route(bool stream);
  BasicVoltTtl<NamePart> ttl();
};
class NetezzaParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  void pagination(SelectStatement &) override;
  void tableRevision(TableSource &, bool rowSource) override;
  void tableRevisionAfterAlias(TableSource &, bool rowSource) override;
  ExprId postfix(ExprId) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  void placement(DdlSyntax &, bool distribution);
  NetezzaBackup backup();
  std::uint64_t retention(bool temporary);
  Statement statistics();
  Statement groom();
};
class TeradataParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectPrefix(SelectStatement &) override;
  void selectAfterBody(SelectStatement &) override;
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  void tableStorePrefix(DdlSyntax &) override;
  bool allowsGlobalTemporaryTables() const override { return true; }
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool ctasColumnListAhead() const;
  bool customTableOption(DdlSyntax &) override;
  void sampleAmounts(TeradataSample::Group &);
  void sampleKeywords(std::initializer_list<const char *>);
};
class ExasolParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  void pagination(SelectStatement &) override;
  bool customTableElement(DdlSyntax &) override;
  bool nameToken() const override;
  ExprId specializedValue() override;
  bool customAliasBoundary() const override;
  bool hierarchyAhead() const;
  void hierarchyClause(SelectStatement &) override;
  bool allowsImplicitSelectSource() const;
  void rowPreferenceClause(Statement &) override;
  void selectAfterBody(SelectStatement &) override;
  std::size_t preferenceTerm(ExasolSkyline &, unsigned precedence, std::size_t depth);
  bool preferenceGroup();
  std::vector<std::size_t> skylineParenEnds_;
};
class QuestDbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::optional<JoinKind> dialectJoinOperator(Relation &) override;
  bool dialectJoinCondition(Relation &) override;
  bool nativeTimeJoinAhead() const;
  void fromPrimarySuffix(TableSource &) override;
  bool customTableOption(DdlSyntax &) override;
  void beforeSelectOrder(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  ExprId nameExpression();
};
class DataFusionSqlParser : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  bool nameToken() const override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
};
class InfluxDb3Parser final : public DataFusionSqlParser {
public:
  using DataFusionSqlParser::DataFusionSqlParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class CnosDbParser final : public DataFusionSqlParser {
public:
  using DataFusionSqlParser::DataFusionSqlParser;

private:
  Statement inspectionStatement() override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  CnosDbDatabaseOption databaseOption(bool alter);
  CodecOption cnosDbCodec(bool requireKnown = false);
  void validateDialectStatement(const Statement &) override;
};
class TdengineParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void beforeSelectOrder(SelectStatement &) override;
  ExprId specializedValue() override;
  void pagination(SelectStatement &) override;
  TdengineDuration duration(bool positive);
};
class IoTDbTreeParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const override { return at("ROOT"); }
  TableSource dialectRowSource() override;
  ExprId specializedValue() override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
  std::optional<Statement> dialectStatement() override;
  BasicIoTDbPath<NamePart> path(bool allowWildcard, std::size_t minimumParts);
  std::uint64_t unsignedInteger();
  std::vector<std::pair<std::string, std::string>> properties();
  BasicIoTDbMeasurement<NamePart> measurement(NamePart, bool aligned, std::size_t begin);
  Statement createTreeObject();
  Statement insertTreeData();
  Statement treePathCommand();
};
class IoTDbTableParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  bool nullOrdering() const override { return true; }
  std::optional<IoTDbColumnRole> columnRole();
  bool customColumnType(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void pagination(SelectStatement &) override;
};
class IgniteParser : public Parser {
public:
  using Parser::Parser;

protected:
  std::optional<Statement> dialectStatement() override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  bool dialectExplainAhead() const override { return at("EXPLAIN") && at("PLAN", 1); }
  Statement dialectExplain() override;
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};
class Ignite2Parser final : public IgniteParser {
public:
  using IgniteParser::IgniteParser;

private:
  bool customTableOption(DdlSyntax &) override;
  void selectPrefix(SelectStatement &) override;
};
class Ignite3Parser final : public IgniteParser {
public:
  using IgniteParser::IgniteParser;

private:
  std::optional<Statement> dialectStatement() override;
  bool customTableOption(DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &) override;
  void zoneOptions(BasicIgniteZone<NamePart> &, bool creating);
  void zoneOption(BasicIgniteZone<NamePart> &);
};
class AccessParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectBeforeQuantifier(SelectStatement &) override;
  void selectPrefix(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
};
class InterSystemsParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class EmbeddedJavaParser : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nullOrdering() const override { return true; }
  bool supportsGeneratedIdentity() const override { return true; }
  bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool ctasColumnListAhead() const;
};
class HsqlDbParser final : public EmbeddedJavaParser {
public:
  using EmbeddedJavaParser::EmbeddedJavaParser;

private:
  bool dialectExplainAhead() const override { return at("EXPLAIN") && at("PLAN", 1); }
  Statement dialectExplain() override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customGeneratedAs(BasicColumnSpec<NamePart, QualifiedName> &, IdentityKind) override;
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void tableRevision(TableSource &, bool rowSource) override;
  void tableRevisionAfterAlias(TableSource &, bool rowSource) override;
  ExprId postfix(ExprId base) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int) override;
  std::vector<ExprId> periodBounds();
  BasicHsqlDbPeriod<NamePart> period();
  void requireTemporalVersion(SourceRange);
  void offerTemporal(std::initializer_list<const char *>);
  bool temporalBound_ = false;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class DerbyParser final : public EmbeddedJavaParser {
public:
  using EmbeddedJavaParser::EmbeddedJavaParser;

private:
  bool dialectRowSourceAhead() const override { return at("TABLE") && at("(", 1); }
  TableSource dialectRowSource() override;
  std::optional<Statement> dialectStatement() override;
  Statement triggerStatement() override;
  void validateDialectStatement(const Statement &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class FirebirdParser final : public Parser {
public:
  using Parser::Parser;

private:
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  std::shared_ptr<const FirebirdLiteralCharset> literalCharset();
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  bool callAhead() const override { return at("CALL") || (at("EXECUTE") && at("PROCEDURE", 1)); }
  Statement callStatement() override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  bool nameToken() const override;
  void selectBeforeQuantifier(SelectStatement &) override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void beforeWriteReturning(Statement &) override;
  Statement update() override;
  void rowsClause(Statement &);
  bool firstSkipBoundAhead() const;
  ExprId firstSkipValue();
  bool nullOrdering() const override { return true; }
  std::string_view requiredFromMessage() const override { return "Firebird SELECT requires FROM"; }
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2Parser : public Parser {
public:
  using Parser::Parser;

private:
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  bool dialectExplainAhead() const override { return at("EXPLAIN"); }
  Statement dialectExplain() override;
  void writeStatementTail(Statement &) override;
  void pagination(SelectStatement &) override;
  std::optional<Db2Isolation> isolationLevel();
  bool customTableElement(DdlSyntax &) override;
  Statement setIsolation();
  Statement setPath();
  Statement setLockTimeout();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::string_view requiredFromMessage() const override;
  void queryTail(SelectStatement &) override;
  bool nullOrdering() const override { return true; }
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2iParser final : public Db2Parser {
public:
  using Db2Parser::Db2Parser;

private:
  std::optional<Statement> dialectStatement() override;
  Statement labelStatement();
  ExprId specializedValue() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnType(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool allowsCreateOrReplace(ObjectKind) const override;
  Db2iPhysicalName physicalName();
};
class Db2zParser final : public Db2Parser {
public:
  using Db2Parser::Db2Parser;

private:
  std::optional<Statement> dialectStatement() override;
  Db2zIdentifier storageName();
  Db2zEncodingClause encodingScheme();
  Db2zDatabaseOptions databaseOptions(bool create);
  Db2zStorageGroupOptions stogroupOptions(bool create);
  void tableSpaceCommand(Db2zStorageCommand &, StatementKind);
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool db2zTableOption(DdlSyntax &, bool create);
  Db2zTableLocation tableLocation();
  bool tableSpaceOption(Db2zTableSpaceOptions &, bool create);
  bool spaceTuningOption(Db2zSpaceTuning &, bool alter);
  Db2zSpacePartition spacePartition(bool alter);
  Db2zSpaceValue<std::uint64_t> spaceNumber();
  Db2zSpaceValue<std::int64_t> spaceSignedNumber();
  Db2zSpaceValue<bool> spaceYesNo();
  std::vector<Db2zIdentifier> storageVolumes();
};
class OracleParser : public Parser {
public:
  using Parser::Parser;

private:
  ExprId postfix(ExprId base) override;
  bool privilegeStatementAhead() const override;
  Statement privilegeStatement() override;
  bool nameToken() const override;
  bool dialectRowSourceAhead() const override;
  TableSource dialectRowSource() override;
  void hierarchyClause(SelectStatement &) override;
  Statement packageStatement() override;
  DdlGrammar ddlGrammar() const override;

protected:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &) override;
  ExprId paginationExpression();
  bool tableAliasWithAS() const override { return false; }
  std::string_view requiredFromMessage() const override {
    return "FROM is required by the Oracle 12c/19c grammar baseline";
  }
  bool nullOrdering() const override { return true; }
  std::pair<std::string, int> binaryOperator() const override;
};
class TimesTenParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  void selectBeforeQuantifier(SelectStatement &) override;
  void pagination(SelectStatement &) override {}
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  ExprId pageBound();
  TimesTenAgingPeriod period();
};
class SunDbParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  BasicSunDbShard<NamePart> shard(SunDbPlacement placement);
};
class OscarParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  std::string_view requiredFromMessage() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
};
class XuguParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const override { return {}; }
  bool customTableOption(DdlSyntax &) override;
  void tableRevision(TableSource &, bool rowSource) override;
  BasicXuguPartitionLevel<NamePart> partitionLevel(bool subpartition);
};
class OceanBaseOracleParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  DmlGrammar dmlGrammar() const override;
  bool dialectExplainAhead() const override;
  Statement dialectExplain() override { return oceanBaseExplain(); }
};
class YashanParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool tableLayout(DdlSyntax &, bool altering);
};
class DamengParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const override { return {}; }
  bool tableAliasWithAS() const override { return true; }
  void beforeSelectOrder(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &) override;
  bool dialectExplainAhead() const override { return at("EXPLAIN"); }
  Statement dialectExplain() override;
  ExprId limitValue() override;
};
class SQLiteParser : public Parser {
public:
  using Parser::Parser;

private:
  Statement pragmaStatement() override;
  void createVirtualTable(DdlSyntax &) override;
  Statement triggerStatement() override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool nullOrdering() const override { return true; }
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const override;
};
class CloudflareD1Parser final : public SQLiteParser {
public:
  using SQLiteParser::SQLiteParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class SQLServerParser : public Parser {
public:
  using Parser::Parser;

protected:
  std::optional<Statement> dialectStatement() override;
  bool nameToken() const override;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;

private:
  ExprId postfix(ExprId base) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  bool privilegeStatementAhead() const override;
  Statement privilegeStatement() override;
  bool functionNameToken() const override;
  bool contextualIdentifier(std::string_view) const override;
  void selectPrefix(SelectStatement &) override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  virtual ExprId topExpression() { return limitValue(); }
  virtual void validateTopPercent() const;
  ExprId limitValue() override;
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const override;
};
class BabelfishParser final : public SQLServerParser {
public:
  using SQLServerParser::SQLServerParser;

private:
  ExprId topExpression() override;
  void validateTopPercent() const override;
  bool sessionStatementAhead() const override;
  Statement sessionStatement() override;
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void dmlTop(Statement &) override;
  void validateDialectStatement(const Statement &) override;
  void finishDialectStatement(Statement &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool rowversionType(const QualifiedName &) const;
  void reportSettingError(SourceRange, std::string);
};
class SapAseParser final : public SQLServerParser {
public:
  using SQLServerParser::SQLServerParser;

private:
  bool nameToken() const override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void dmlTop(Statement &) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void finishDialectStatement(Statement &) override;
  void selectAfterProjections(SelectStatement &, bool) override;
  void typePrefix(BasicTypeSpec<QualifiedName> &) override;
  ExprId unsignedCount(std::string_view clause);
  ExprId pageCount();
};
class SynapseParser final : public SQLServerParser {
public:
  using SQLServerParser::SQLServerParser;

private:
  std::optional<Statement> dialectStatement() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  void validateColumnType(const BasicTypeSpec<QualifiedName> &) override;
  void layoutOptions(BasicSynapseTable<NamePart> &);
};
class EdbAdvancedServerParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  Statement synonymStatement();
  Statement databaseLinkStatement();
  Statement sessionStatement() override;
  bool customTableOption(DdlSyntax &) override;
  ExprId specializedValue() override;
  bool bareProjectionAliasToken() const override;
  std::pair<std::string, int> binaryOperator() const override;
  bool customAliasBoundary() const override;
  void hierarchyClause(SelectStatement &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
};
class FabricWarehouseParser final : public SQLServerParser {
public:
  using SQLServerParser::SQLServerParser;

private:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &) override;
  void validateDialectStatement(const Statement &) override;
  void validateColumnType(const BasicTypeSpec<QualifiedName> &) override;
  void validateColumn(const BasicColumnSpec<NamePart, QualifiedName> &, bool adding);
  void selectAfterProjections(SelectStatement &, bool embedded) override;
  std::optional<Statement> dialectStatement() override;
  void queryTail(SelectStatement &) override;
  void finishDialectStatement(Statement &) override;
};
// Distinct product frontends share the supported MySQL-compatible grammar.
class MariaDBParser : public MySQLParser {
public:
  explicit MariaDBParser(Compilation &);
protected:
  ExprId specializedValue() override;
  void sequenceOptions(DdlSyntax &, bool alter) override;
  DmlGrammar dmlGrammar() const override;
  int precedence(std::string_view op) const override;
};
class MariaDbOracleParser final : public MariaDBParser {
public:
  using MariaDBParser::MariaDBParser;

private:
  std::pair<std::string, int> binaryOperator() const override;
  ExprId specializedValue() override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void afterSelectFrom(SelectStatement &) override;
};
class OceanBaseParser final : public MySQLParser {
public:
  explicit OceanBaseParser(Compilation &);

private:
  DdlGrammar ddlGrammar() const override;
  Statement inspectionStatement() override;
  bool dialectExplainAhead() const override;
  Statement dialectExplain() override { return oceanBaseExplain(); }
};
class TiDBParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool nameToken() const override;
  void validateColumnType(const BasicTypeSpec<QualifiedName> &) override;
  DdlGrammar ddlGrammar() const override;
  Statement inspectionStatement() override;
  Statement triggerStatement() override;
};
} // namespace quesail::sql::compiler
