#pragma once
#include "types.hpp"
#include <functional>
#include <stdexcept>

namespace quesail {
struct CatalogNode;
struct CatalogResult;
struct NamespaceResult;
enum class OracleInputKind { Number, Blob, Clob, NationalClob };
struct OracleInput {
    OracleInputKind kind;
    QByteArray bytes;
};
enum class JdbcMetadata : quint8 {
    Schemas, Tables, Columns, PrimaryKeys, Functions, Procedures,
    CurrentSchema = 6, ExportedKeys = 7, CurrentCatalog = 8, FunctionColumns = 9, ProcedureColumns = 10,
    SpannerDatabaseDdl = 11, ImportedKeys = 12, Indexes = 13,
    AccessTables = 14, AccessQueries = 15, AccessProperties = 16, PhoenixTablePermissions = 17, TransactionSupport = 18,
    GenericCapabilities = 19, GenericSchemas = 20, GenericRelations = 21, GenericColumns = 22,
    GenericPrimaryKeys = 23, GenericIndexes = 24, GenericForeignKeys = 25,
    GenericFunctions = 26, GenericProcedures = 27, GenericFunctionColumns = 28, GenericProcedureColumns = 29,
    TransactionalDdl = 30
};
enum class IrisSourceAction : quint8 { ReadMethod, SaveMethod, CompileMethod, ReadTrigger, SaveTrigger, CompileTrigger, ReadQuery, SaveQuery, CompileQuery, ExportDdl, ValidateIndexes, TuneCacheTable };
struct IrisSourceRequest {
    IrisSourceAction action=IrisSourceAction::ReadMethod;
    QString className,memberName,expectedBody,body;
};
struct JdbcTypedParameter {
    int type = 0; // java.sql.Types
    QVariant value;
};
struct JdbcCallParameter {
    QString name, typeName;
    int type = 0; // java.sql.Types
    bool input = false, output = false;
    QVariant value;
};

enum class JdbcDebugAction : quint8 { Inspect, Start, Refresh, Continue, StepInto, StepOver, StepOut, Stop };
struct JdbcDebugRequest {
    JdbcDebugAction action = JdbcDebugAction::Inspect;
    QString invocation;
    qint64 objectId = 0;
    int subprogramId = 0, version = 0;
    QVector<int> lines;
};
struct JdbcDebugState {
    bool active = false;
    qint64 objectId = 0;
    int subprogramId = 0, line = 0;
    QVector<QVector<QVariant>> frames, variables;
};

struct CqlPage {
    QueryResult result;
    QByteArray nextState;
};

class Database {
protected:
    using Preview = std::function<void(const QueryResult &)>;
    Preview preview_;
    bool definitionMode_=false;
public:
    virtual ~Database() = default;
    virtual QueryResult execute(const QString&, QueryLimits, const Cancellation&) = 0;
    virtual QueryResult executeAgentRead(const QString&, QueryLimits, const Cancellation&,
                                         const QVector<QVariant>& = {}) {
        throw std::runtime_error("This driver has no restricted read-only SQL executor.");
    }
    virtual QueryResult executeBound(const QString&,const QVector<QVariant>&,QueryLimits,const Cancellation&) {
        throw std::runtime_error("此驱动尚未实现参数绑定");
    }
    virtual QueryResult executeJdbcPage(const QString&, const QVector<QVariant>&, int, QueryLimits,
                                        const Cancellation&) {
        throw std::runtime_error("此驱动没有通用 JDBC 分页接口");
    }
    virtual QueryResult executeJdbcWithWarnings(const QString&, const QVector<QVariant>&, QueryLimits,
                                                const Cancellation&) {
        throw std::runtime_error("此驱动没有通用 JDBC 会话跟踪接口");
    }
    virtual QueryResult executeJdbcCall(const QString&, const QVector<JdbcCallParameter>&, QueryLimits,
                                        const Cancellation&, bool collectWarnings = false) {
        Q_UNUSED(collectWarnings);
        throw std::runtime_error("此驱动没有 JDBC 例程调用接口");
    }
    virtual JdbcDebugState jdbcDebug(const JdbcDebugRequest&, const Cancellation&) {
        throw std::runtime_error("此驱动没有 JDBC 调试接口");
    }
    virtual QueryResult readPreparedPlan(const QString&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供预编译执行计划");
    }
    QueryResult executeWithPreview(const QString &, const QVector<QVariant> *, QueryLimits,
                                   const Cancellation &, Preview);
    // Schema editors may submit one compound CREATE TRIGGER to the native driver.
    QueryResult executeDefinition(const QString&,QueryLimits,const Cancellation&,
                                  const QVector<QVariant>& values = {});
    virtual TransactionState transactionState()const{return TransactionState::Unknown;}
    virtual bool healthy()const{return true;}
    virtual void setAutoCommit(bool){}
    virtual void setJdbcSerializable(const Cancellation&) {
        throw std::runtime_error("此驱动不支持 JDBC 可串行化事务。");
    }
    virtual void setQuerySchema(const QString&,const Cancellation&) {
        throw std::runtime_error("此驱动不支持客户端 Schema 切换");
    }
    virtual QueryResult transaction(TransactionAction,const Cancellation&);
    virtual CatalogResult nativeCatalog(const CatalogNode&,const Cancellation&);
    virtual CqlPage readCqlPage(const QString&, const QVector<QVariant>&, const QByteArray&,
                                QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动不提供 CQL 分页");
    }
    virtual QueryResult jdbcMetadata(JdbcMetadata, const QString&, const QString&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 JDBC 元数据");
    }
    virtual NamespaceResult dropDb2Schema(const QString&, const Cancellation&);
    virtual QString readDb2SchemaDdl(const QString&, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Db2 结构导出");
    }
    virtual QString readDb2TableDdl(const QString&, const QString&, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Db2 表结构导出");
    }
    virtual QueryResult irisSource(const IrisSourceRequest&,const Cancellation&) {
        throw std::runtime_error("此驱动未提供 IRIS 源码访问");
    }
    virtual QueryResult redisKeys(QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Redis 键列表");
    }
    virtual QueryResult redisScan(const RedisScanRequest&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Redis 游标扫描");
    }
    virtual QueryResult redisOperation(const RedisOperationRequest&, QueryLimits, const Cancellation&,
                                       const std::function<void(const QueryResult&)> & = {}) {
        throw std::runtime_error("此驱动不支持 Redis 工作台操作");
    }
    virtual QueryResult redisPreview(const QByteArray&, QueryLimits, const Cancellation&, const RedisValuePage& = {}) {
        throw std::runtime_error("此驱动未提供 Redis 键预览");
    }
    virtual QStringList tables() = 0;
    virtual QString serverVersion() = 0;
};
struct DriverInfo { DatabaseKind id; QString name, provider, status; bool ready; int defaultPort; };
QVector<DriverInfo> driverRegistry();
QVector<DatabaseKind> availableDrivers();
std::unique_ptr<Database> connectDatabase(const ConnectionProfile&);
// Creates only project-owned demo data. Existing arbitrary files are never overwritten.
QString ensureDemoDatabase(const QString& directory);
}
Q_DECLARE_METATYPE(quesail::OracleInput)
Q_DECLARE_METATYPE(quesail::JdbcTypedParameter)
