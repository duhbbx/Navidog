#pragma once
#include <QMap>
#include "estimated_plan.hpp"
#include "database_types.hpp"
#include "connection_options.hpp"
#include "sql_analysis.hpp"
#include "sql.hpp"
#include "query_trace.hpp"
#include <QMetaType>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <atomic>
#include <memory>
#include <optional>
#include <tuple>

namespace quesail {
struct ConnectionProfile {
    QString groupId,notes;
    AdvancedConnectionOptions advanced;
    SslConnectionOptions ssl;
    SshConnectionOptions ssh;
    QVector<SshConnectionOptions> sshJumps; // Resolved runtime credentials in jump order.
    HttpConnectionOptions http;
    OracleConnectionOptions oracle;
    RedisConnectionOptions redis;
    int interSystemsAtelierPort = 0;
    bool interSystemsAtelierTls = true;
    QString jdbcDriverJar, jdbcDriverClass, jdbcConnectionUrl, cacheJava, bigQueryLocation, bigQueryMaxBilled;
    QString mongoAuthDatabase, databendWarehouse, kafkaSasl, cnosTenant, tdWsLibrary, hiveHttpPath, hivePrincipal, hiveJava, hiveKrb5Config, cassandraConsistency;
    bool h2File = false, iotdbTable = false;
    QString credentialStorePath; // Runtime workspace binding; never serialized.
    QString sparkJdbcSchema; // Non-null when database is a runtime Spark catalog.
    bool secretsLoaded=false;
    bool savePassword=false;
    // Runtime transport endpoint. Never serialized or entered in the settings form.
    bool firebirdSnapshotReads = false; // Per-operation isolation for read-only SQL export.
    QString transportHost;
    int transportPort=0;
    QString id, name, host = "localhost", database, user, password;
    DatabaseKind driver = DatabaseKind::SQLite;
    DatabaseVersion version = DatabaseVersion::Auto, detectedVersion = DatabaseVersion::Unknown;
    QString serverVersion;
    CredentialSource credentialSource = CredentialSource::Prompt;
    QString credentialContainer, credentialVariable;
    int port = 5432;
    bool readOnly = false;
    bool tls = true;
    bool operator==(const ConnectionProfile& p)const {
        return std::tie(advanced,ssl,ssh,http,oracle,redis,interSystemsAtelierPort,interSystemsAtelierTls,jdbcDriverJar,jdbcDriverClass,jdbcConnectionUrl,cacheJava,bigQueryLocation,bigQueryMaxBilled,mongoAuthDatabase,databendWarehouse,kafkaSasl,cnosTenant,tdWsLibrary,hiveHttpPath,hivePrincipal,hiveJava,hiveKrb5Config,cassandraConsistency,sparkJdbcSchema,h2File,iotdbTable,savePassword,notes,groupId,id,name,host,database,user,password,driver,version,detectedVersion,serverVersion,credentialSource,credentialContainer,credentialVariable,port,readOnly,tls,firebirdSnapshotReads)==std::tie(p.advanced,p.ssl,p.ssh,p.http,p.oracle,p.redis,p.interSystemsAtelierPort,p.interSystemsAtelierTls,p.jdbcDriverJar,p.jdbcDriverClass,p.jdbcConnectionUrl,p.cacheJava,p.bigQueryLocation,p.bigQueryMaxBilled,p.mongoAuthDatabase,p.databendWarehouse,p.kafkaSasl,p.cnosTenant,p.tdWsLibrary,p.hiveHttpPath,p.hivePrincipal,p.hiveJava,p.hiveKrb5Config,p.cassandraConsistency,p.sparkJdbcSchema,p.h2File,p.iotdbTable,p.savePassword,p.notes,p.groupId,p.id,p.name,p.host,p.database,p.user,p.password,p.driver,p.version,p.detectedVersion,p.serverVersion,p.credentialSource,p.credentialContainer,p.credentialVariable,p.port,p.readOnly,p.tls,p.firebirdSnapshotReads);
    }
    bool operator!=(const ConnectionProfile& p)const{return !(*this==p);}
};
struct ConnectionGroup { QString id, name; };
struct WorkspaceProfiles { QVector<ConnectionProfile> connections; QVector<ConnectionGroup> groups; };
enum class TransactionState { Idle, Active, Failed, Unknown, Unavailable };
enum class TransactionAction { None, Begin, Commit, Rollback };
struct BoundQueryMarker {
    int begin, end, valueIndex; // Relative UTF-8 offsets in original SQL.
};
struct BoundQueryStatement {
    int index = 0;
    QString original, sql;
    QVector<QVariant> values;
    QVector<BoundQueryMarker> markers;
};
struct RedisScanRequest {
    QByteArray cursor = "0";
    QByteArray pattern;
    enum class Scope { Key, Value, KeyOrValue };
    Scope scope = Scope::Key;
    QByteArray valueContains, type;
    bool persistentOnly = false;
    bool includeMetadata = false;
};
struct RedisValuePage {
    QByteArray cursor;
    QByteArray minimumScore, maximumScore;
    bool descending = false;
    bool streamGroups = false;
    QByteArray memberContains;
    int stringPreviewBytes = 0;
};
enum class RedisOperation {
    Snapshot, Edit, Expire, Remove, Restore, Info, Topology, Analyze, Monitor,
    SlowLog, PubSubOpen, PubSubSubscribe, PubSubRead, PubSubPublish, Create, RemoveMember,
    FlushDatabase, FlushInstance, DatabaseProperties
};
enum class RedisEditKind { String, HashField, ListItem, SetMember, SortedMember, StreamEntry };
struct RedisKeySnapshot {
    QByteArray key, dump;
    qint64 expiresAtMs = -1;
};
struct RedisOperationRequest {
    RedisOperation operation = RedisOperation::Info;
    RedisEditKind editKind = RedisEditKind::String;
    QVector<QByteArray> keys;
    QVector<RedisKeySnapshot> entries;
    QByteArray field, value, score, pattern;
    qint64 number = 0;
};
struct QueryExecutionOptions {
    QString sessionId;
    bool autoCommit=true,explain=false,analyzeOnly=false;
    TransactionAction transaction=TransactionAction::None;
    QString schema;
    std::optional<QByteArray> redisKey;
    RedisValuePage redisValuePage;
    std::optional<RedisScanRequest> redisScan;
    std::optional<RedisOperationRequest> redisOperation;
    QVector<BoundQueryStatement> bindings;
    bool traceStatements = false;
    bool trackSessionDatabase = false;
    bool confirmedRedisFlush = false;
    bool trackResultSource = false;
    int statementLimit = sql::defaultQueryStatements;
    bool atomicScript = false;
};
struct QueryLimits {
    int maxRows = 1000;
    qint64 maxBytes = 16 * 1024 * 1024;
    int maxCellBytes = 64 * 1024;
    bool rejectInvalidTextEncoding = false;
};
enum class CachedRecordKind { None, EtcdKey, EtcdV2Key, ZooKeeperNode, ConsulKey, NacosConfig, NacosHistory };

struct QueryResult {
    QVector<QueryResult> moreResults;
    QStringList columns;
    // Aligned with columns; empty entries mean the driver has no declared type.
    QStringList columnTypes;
    // Reported by the actual JDBC session when a custom driver returns the result.
    QString jdbcProduct;
    QVector<quint32> columnTableOids;
    QMap<QString,QString> postgresOutputSettings;
    QVector<QVector<QVariant>> rows;
    QString error;
    QByteArray redisNextCursor;
    QString redisType;
    std::optional<qint64> redisTtlMs;
    std::optional<int> redisSelectedDatabase;
    QVector<RedisKeySnapshot> redisSnapshots;
    QByteArray redisRawValue;
    QVector<std::optional<QByteArray>> redisMembers;
    std::optional<qint64> redisValueLength, redisKeyCount;
    qint64 affectedRows = 0, elapsedMs = 0, cachedBytes = 0;
    bool truncated = false, cancelled = false, cellTruncated = false;
    bool executionUnknown = false; // Submission succeeded or may have succeeded before transport failed.
    CachedRecordKind cachedRecordKind = CachedRecordKind::None;
    QVariantMap vectorRecordScope;
    QString vectorReadToken;
    int nativeNextPage = 0;
};
struct EditableQuerySnapshot;
struct QueryDataSource {
    QString database, schema, object, filter;
    std::shared_ptr<const EditableQuerySnapshot> editableSnapshot = {};
};
struct QueryOutcome {
    QString profileId,database,sessionId;
    bool explained=false,analyzedOnly=false,metadataChanged=false,sessionContextChanged=false;
    bool catalogChanged=false; // Successful DDL visible to a separate session.
    QString sessionDatabase; // Actual database after a tracked USE on the query session.
    TransactionAction transactionAction=TransactionAction::None;
    QVector<QueryResult> results;
    QStringList statements;
    std::optional<QueryDataSource> dataSource;
    QVector<QueryStatementTrace> statementTrace;
    TransactionState transactionState=TransactionState::Idle;
    int executedStatements=0,failedStatement=-1;
    bool sessionClosed=false;
    QString sshHostKey,sshFingerprint;
    bool sshHostKeyMismatch=false;
    int sshHostKeyHop=-1;
    QString serverVersion;
    DatabaseVersion detectedVersion = DatabaseVersion::Unknown;
    QueryResult result;
    QStringList tables;
    SqlExecutionAnalysis analysis;
    EstimatedPlan estimatedPlan;
    int attemptedStatements=0; // Original statements actually handed to a driver.
    bool scriptCommitted = false, scriptRolledBack = false;
};
using Cancellation = std::shared_ptr<std::atomic_bool>;
inline Cancellation cancellation() { return std::make_shared<std::atomic_bool>(false); }
}
Q_DECLARE_METATYPE(quesail::QueryResult)
Q_DECLARE_METATYPE(quesail::QueryOutcome)
