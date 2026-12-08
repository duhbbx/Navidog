#include "quesail/bigquery.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/cql_table_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/etcd_commands.hpp"
#include "quesail/consul_commands.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_service.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/zookeeper_commands.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include "quesail/db2_materialized_query.hpp"
#include "quesail/database.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include <QElapsedTimer>
#include <QHash>
#include <QSemaphore>
#include <QTimer>
#include <QPointer>
#include <QScopeGuard>
#include <map>
#include <functional>

namespace quesail {
class QueryWorker : public QObject {
public:
    struct Session {
        ConnectionProfile profile;
        std::unique_ptr<Database> db;
        QString schema;
        bool catalogChangesPending=false;
        bool autoCommit=true,protectedSessionContext=false;
    };
    std::map<QString, Session> sessions;
    Session& session(const ConnectionProfile& profile,const QString& sessionId={}) {
        // One session per saved profile/database context, all owned by this worker.
        const auto key = profile.id + QChar(0x1f) + profile.database + (sessionId.isEmpty()?QString{}:QChar(0x1f)+sessionId);
        auto it = sessions.find(key);
        if (it == sessions.end()) {
            if(profile.advanced.maxSessions>0){int count=0;for(const auto& entry:sessions)if(entry.second.db && entry.second.profile.id==profile.id)++count;if(count>=profile.advanced.maxSessions)throw std::runtime_error("已达到此连接设置的会话数量上限");}
            if (sessions.size() >= 16) throw std::runtime_error("已达到 16 个会话上限，请断开不再使用的连接");
            it = sessions.emplace(key, Session{}).first;
        }
        auto& session = it->second;
        auto comparable=profile; comparable.notes=session.profile.notes; comparable.name=session.profile.name; comparable.groupId=session.profile.groupId; comparable.version=session.profile.version; comparable.detectedVersion=session.profile.detectedVersion; comparable.serverVersion=session.profile.serverVersion;
        if (!session.db || session.profile != comparable) {
            session.db.reset(); session.catalogChangesPending=false;session.autoCommit=true;session.protectedSessionContext=false;
            session.db = connectDatabase(profile); session.profile = profile;session.schema.clear();
        }
        return session;
    }
    QStringList connectedProfiles() const {
        QStringList ids;
        for (const auto& entry : sessions) if (entry.second.db && !ids.contains(entry.second.profile.id)) ids << entry.second.profile.id;
        return ids;
    }
    void disconnectProfile(const QString& id) {
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (it->second.profile.id == id || it->first.startsWith(id + QChar(0x1f))) it = sessions.erase(it); else ++it;
        }
    }
    QString checkFirebirdDefinitionChange(const ConnectionProfile& profile,const Cancellation& cancel) {
        if(profile.driver!=DatabaseKind::Firebird)return {};
        const auto matches=[&](const Session& s){return s.db && s.profile.id==profile.id && s.profile.database==profile.database;};
        for(const auto& entry:sessions)
            if(matches(entry.second) && entry.second.db->transactionState()!=TransactionState::Idle)
                return "Firebird 查询会话仍有未结束的事务；请先提交或回滚，再修改对象定义。";
        for(auto& entry:sessions)if(matches(entry.second)) {
            auto& session=entry.second;
            if(session.protectedSessionContext)return "Firebird 查询会话包含 SET 会话设置，已保留该连接；请先显式断开相关查询连接，再修改定义。";
            // Inspect without leaving a new transaction in a manually committed tab.
            session.db->setAutoCommit(true);QString reason;
            try {
                const auto exists=[&](const QString& sql) {
                    const auto r=session.db->execute(sql,{1,2048,256},cancel);
                    if(r.cancelled || cancel->load())throw std::runtime_error("操作已停止");
                    if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());
                    if(r.truncated || r.cellTruncated)throw std::runtime_error("Firebird 会话状态检查不完整");
                    return !r.rows.isEmpty();
                };
                if(exists("SELECT FIRST 1 1 FROM RDB$RELATIONS WHERE RDB$RELATION_TYPE=4"))
                    reason="Firebird 数据库含保持会话数据的临时表，已保留查询连接；请先处理临时表数据并显式断开相关连接，再修改定义。";
                else if(exists("SELECT FIRST 1 1 FROM MON$CONTEXT_VARIABLES WHERE MON$ATTACHMENT_ID=CURRENT_CONNECTION"))
                    reason="Firebird 查询会话包含会话上下文变量，已保留该连接；请先显式断开相关查询连接，再修改定义。";
            } catch(...) {session.db->setAutoCommit(session.autoCommit);throw;}
            session.db->setAutoCommit(session.autoCommit);if(!reason.isEmpty())return reason;
        }
        return {};
    }
    void releaseFirebirdDefinitionSessions(const ConnectionProfile& profile) {
        const auto matches=[&](const Session& s){return s.db && s.profile.id==profile.id && s.profile.database==profile.database;};
        // Firebird retains compiled routine dependencies until the attachment closes,
        // even after a result statement is freed. Release only idle attachments.
        for(auto it=sessions.begin();it!=sessions.end();) {
            if(matches(it->second))it=sessions.erase(it);else ++it;
        }
    }
    QueryOutcome execute(const ConnectionProfile& profile,const QString& script,QueryLimits limits,const Cancellation& cancel,const QueryExecutionOptions& options,const std::function<void()>& connected={},const std::function<void()>& structureChanged={},
                         const std::function<void(const QueryResult &)> &preview={}) {
        const OperationTimer timing(options.analyzeOnly ? TimedOperation::SqlAnalyze
            : options.explain ? TimedOperation::Explain : TimedOperation::QueryExecute);
        QElapsedTimer timer;timer.start();QueryOutcome outcome;outcome.profileId=profile.id;outcome.database=profile.database;outcome.sessionId=options.sessionId;outcome.transactionAction=options.transaction;const auto key=profile.id+QChar(0x1f)+profile.database+(options.sessionId.isEmpty()?QString{}:QChar(0x1f)+options.sessionId);
        auto cancelledBeforeExecution=[&]{outcome.result.cancelled=true;outcome.result.elapsedMs=timer.elapsed();auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();return outcome;};
        if ((isCommandDatabase(profile.driver) && !isRedisFamily(profile.driver)) ||
            (usesRemoteSqliteDialect(profile.driver) && isSqliteHttpInfoCommand(script))) {
            const bool mongo = isMongoFamily(profile.driver);
            outcome.transactionState=TransactionState::Unavailable;
            try {
                if (options.explain && mongo) {
                    outcome.explained = true;
                    outcome.estimatedPlan.driver = profile.driver;
                    outcome.result = readQueryPlan(profile, script, limits, cancel, connected, {},
                                                  &outcome.estimatedPlan.request);
                    auto trace = std::move(outcome.estimatedPlan.request);
                    outcome.estimatedPlan = decodeEstimatedPlan(profile.driver, outcome.result);
                    outcome.estimatedPlan.request = std::move(trace);
                    outcome.results << outcome.result;
                    outcome.result.elapsedMs = timer.elapsed();
                    return outcome;
                }
                if(options.explain || options.analyzeOnly || options.transaction!=TransactionAction::None)
                    throw std::runtime_error((databaseKindName(profile.driver) + " 查询页不支持此操作").toStdString());
                if(cancel->load()) return cancelledBeforeExecution();
                auto& active=session(profile,options.sessionId);
                if(connected)connected();
                outcome.serverVersion=active.db->serverVersion();
                outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);
                outcome.attemptedStatements=1;
                if (options.traceStatements && !cancel->load())
                    outcome.statementTrace << QueryStatementTrace{0, 0, int(script.size()), queryTraceText(script)};
                outcome.result=preview ? active.db->executeWithPreview(script,nullptr,limits,cancel,preview)
                                       : active.db->execute(script,limits,cancel);
                const auto moreResults = std::move(outcome.result.moreResults);
                outcome.result.moreResults.clear();
                outcome.results << outcome.result;
                outcome.results += moreResults;
                outcome.executedStatements=1;
                const auto command = mongo ? parseDocumentCommand(script).name : QString{};
                const bool mongoCatalog = mongo &&
                    QStringList{"create","drop","dropDatabase","renameCollection","createIndexes","dropIndexes","collMod"}.contains(command);
                const bool neo4jCatalog = profile.driver == DatabaseKind::Neo4j && outcome.result.affectedRows > 0;
                bool searchCatalog=false;
                if (supportsSearchIndexManagement(profile.driver)) {
                    const auto operation=QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString();
                    searchCatalog=profile.driver==DatabaseKind::Meilisearch
                        ? outcome.result.affectedRows>0 && (isSearchIndexChange(operation) || operation=="task")
                        : isSearchIndexChange(operation);
                }
                const bool dynamoCatalog=profile.driver==DatabaseKind::DynamoDb && outcome.result.affectedRows>0 &&
                    QStringList{"createTable","updateTable","deleteTable"}.contains(
                        QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                const bool vectorCatalog = supportsVectorService(profile.driver) && vectorCatalogWrite(profile.driver,
                    QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                const bool etcdCatalog = isEtcd(profile.driver) && isEtcdMutation(
                    QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                const bool zooCatalog=profile.driver==DatabaseKind::ZooKeeper && isZooKeeperMutation(
                    QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                const bool consulCatalog=profile.driver==DatabaseKind::Consul && isConsulKvMutation(
                    QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                const bool nacosCatalog=profile.driver==DatabaseKind::Nacos && isNacosMutation(
                    QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString());
                outcome.catalogChanged = (mongoCatalog || neo4jCatalog || searchCatalog || dynamoCatalog) &&
                    outcome.result.error.isEmpty() && !outcome.result.cancelled;
                outcome.catalogChanged |= vectorCatalog && (outcome.result.executionUnknown ||
                    (outcome.result.error.isEmpty() && !outcome.result.cancelled));
                outcome.catalogChanged |= (etcdCatalog || zooCatalog || consulCatalog || nacosCatalog) &&
                    (outcome.result.executionUnknown || outcome.result.affectedRows==1);
                if(outcome.catalogChanged && structureChanged)structureChanged();
            } catch(const std::exception& error) {
                outcome.result.error=QString::fromUtf8(error.what());
                if (options.explain) {
                    outcome.estimatedPlan.warning = outcome.result.error;
                } else {
                    sessions.erase(key);
                    outcome.sessionClosed=true;
                }
            }
            // Preserve a confirmed write or an uncertain delivery even when Stop
            // arrives between the driver receiving its response and reporting it.
            outcome.result.cancelled|=cancel->load() && !outcome.result.executionUnknown && !outcome.result.affectedRows;
            outcome.result.elapsedMs=timer.elapsed();
            return outcome;
        }
        if(isRedisFamily(profile.driver)) {
            outcome.transactionState=TransactionState::Unavailable;
            try {
                if (options.explain || options.analyzeOnly || options.transaction!=TransactionAction::None)
                    throw std::runtime_error("Redis 使用命令控制台");
                if (cancel->load()) return cancelledBeforeExecution();
                if (options.redisOperation && !options.confirmedRedisFlush &&
                    (options.redisOperation->operation == RedisOperation::FlushDatabase ||
                     options.redisOperation->operation == RedisOperation::FlushInstance)) {
                    outcome.result.error = "清库命令需要在 Redis 命令台确认";
                    return outcome;
                }
                const auto lines = script.split('\n');
                const bool runsCommands = !options.redisOperation && !options.redisScan && !options.redisKey;
                if (runsCommands) {
                    for (const auto &line : lines) {
                        const auto parsed = parseRedisCommand(line);
                        const auto command = classifyRedisConsoleCommand(parsed);
                        if (command == RedisConsoleCommand::SwitchDatabase) {
                            const auto database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
                            outcome.result.error = QString("Redis 命令台固定在当前逻辑库 db%1，请从导航树打开目标库的命令台").arg(database);
                            return outcome;
                        }
                        if (command == RedisConsoleCommand::FlushDatabase || command == RedisConsoleCommand::FlushInstance) {
                            if (!parsed.error.isEmpty()) outcome.result.error = parsed.error;
                            else if (profile.readOnly) outcome.result.error = "Redis 只读连接不能执行清库";
                            else if (!options.confirmedRedisFlush) outcome.result.error = "清库命令需要在 Redis 命令台确认";
                            if (!outcome.result.error.isEmpty()) return outcome;
                        }
                    }
                }
                auto& active=session(profile,options.sessionId);
                if(connected)connected();
                outcome.serverVersion=active.db->serverVersion();
                outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);
                if (options.redisOperation) {
                    outcome.result = active.db->redisOperation(*options.redisOperation, limits, cancel, preview);
                } else if (options.redisScan) {
                    outcome.result = active.db->redisScan(*options.redisScan, limits, cancel);
                } else if(options.redisKey) {
                    outcome.result=active.db->redisPreview(*options.redisKey,limits,cancel,options.redisValuePage);
                    outcome.results << outcome.result;
                } else {
                    int sourceEnd = 0;
                    for(const auto& line:lines) {
                        const int sourceBegin = sourceEnd;
                        sourceEnd = sourceBegin + int(line.size()) + 1;
                        if(cancel->load())break;
                        const auto parsed=parseRedisCommand(line);
                        if(parsed.arguments.isEmpty() && parsed.error.isEmpty())continue;
                        if(outcome.results.size()>=sql::maxQueryStatements || limits.maxBytes<128) {
                            outcome.result.error="已达到 Redis 批处理结果上限，请分批执行";
                            break;
                        }
                        ++outcome.attemptedStatements;
                        if (options.traceStatements)
                            outcome.statementTrace << QueryStatementTrace{outcome.attemptedStatements - 1,
                                sourceBegin, sourceEnd - 1, queryTraceText(line)};
                        const auto command = classifyRedisConsoleCommand(parsed);
                        if (command == RedisConsoleCommand::FlushDatabase || command == RedisConsoleCommand::FlushInstance) {
                            RedisOperationRequest flush;
                            flush.operation = command == RedisConsoleCommand::FlushDatabase
                                ? RedisOperation::FlushDatabase : RedisOperation::FlushInstance;
                            flush.value = parsed.arguments.value(1);
                            outcome.result = active.db->redisOperation(flush, limits, cancel);
                        } else {
                            outcome.result = active.db->execute(line, limits, cancel);
                        }
                        if (!parsed.arguments.isEmpty()) {
                            const auto verb = parsed.arguments.front().toUpper();
                            if (verb == "MULTI" || verb == "WATCH")
                                outcome.sessionContextChanged = true;
                        }
                        limits.maxBytes-=outcome.result.cachedBytes;
                        outcome.results << outcome.result;
                        ++outcome.executedStatements;
                        if(!outcome.result.error.isEmpty() || outcome.result.cancelled)break;
                    }
                }
            } catch(const std::exception& error) {
                outcome.result.error=QString::fromUtf8(error.what());
                sessions.erase(key);
                outcome.sessionClosed=true;
            }
            outcome.result.cancelled|=cancel->load();
            if(cancel->load() && sessions.erase(key))outcome.sessionClosed=true;
            outcome.result.elapsedMs=timer.elapsed();
            return outcome;
        }
        sql::ScriptLimits scriptLimits;
        scriptLimits.statements = std::clamp(options.statementLimit, 1, sql::maxQueryStatements);
        if(options.analyzeOnly) {
            outcome.analyzedOnly=true;
            try {
                const auto d=connectionScriptDialect(profile);
                const auto bytes=script.toUtf8();const auto spans=sql::splitStatements(bytes.toStdString(),d,scriptLimits);
                outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),spans,cancel);
            }catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());}
            outcome.result.cancelled=cancel->load();outcome.result.elapsedMs=timer.elapsed();
            const auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();
            return outcome; // Deliberately before session(), authentication and all database calls.
        }
        if(options.explain){
            outcome.explained=true;outcome.estimatedPlan.driver=profile.driver;try{if(options.bindings.size()>1)throw std::runtime_error("执行计划只能绑定一条语句");auto bytes=script.toUtf8();auto d=connectionScriptDialect(profile);auto spans=sql::splitStatements(bytes.toStdString(),d,scriptLimits);outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),spans,cancel);if(cancel->load())return cancelledBeforeExecution();outcome.result=readQueryPlan(profile,script,limits,cancel,connected,options.schema,&outcome.estimatedPlan.request,
                options.bindings.isEmpty() ? nullptr : &options.bindings.front());auto trace=std::move(outcome.estimatedPlan.request);outcome.estimatedPlan=decodeEstimatedPlan(profile.driver,outcome.result);outcome.estimatedPlan.request=std::move(trace);outcome.results<<outcome.result;}catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());outcome.estimatedPlan.warning=outcome.result.error;}
            outcome.result.cancelled|=cancel->load();auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();outcome.result.elapsedMs=timer.elapsed();return outcome;
        }
        try {
            if(cancel->load())return cancelledBeforeExecution();
            const auto dialect=connectionScriptDialect(profile);
            auto bytes=script.toUtf8();std::vector<sql::StatementSpan> statements;if(options.transaction==TransactionAction::None)statements=sql::splitStatements(bytes.toStdString(),dialect,scriptLimits);
            if(options.transaction==TransactionAction::None)outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),statements,cancel);
            const bool bigQueryScript=profile.driver==DatabaseKind::BigQuery &&
                options.transaction==TransactionAction::None && bigQueryTransactionScript(script);
            if (bigQueryScript) {
                if (!options.bindings.isEmpty())
                    throw std::runtime_error("BigQuery 事务脚本请在脚本中声明和使用变量。");
                statements={{0,std::size_t(bytes.size()),true}};
            }
            QHash<int, const BoundQueryStatement*> bindings;
            for (const auto& bound : options.bindings) {
                if (bound.index < 0 || std::size_t(bound.index) >= statements.size() ||
                    bound.sql.isEmpty() || bound.values.isEmpty() || bindings.contains(bound.index))
                    throw std::runtime_error("SQL 参数与待执行语句不匹配");
                const auto original = sql::statementSource(
                    std::string_view(bytes.constData(), bytes.size()), statements[bound.index], dialect);
                if (bound.original != QString::fromUtf8(original.data(), int(original.size())))
                    throw std::runtime_error("SQL 已变化，请重新绑定参数");
                bindings.insert(bound.index, &bound);
            }
            if(cancel->load())return cancelledBeforeExecution();
            auto& active=session(profile,options.sessionId);
            if(active.schema!=options.schema){
                const auto transactionState=active.db->transactionState();
                if(transactionState!=TransactionState::Idle && transactionState!=TransactionState::Unavailable)throw std::runtime_error("请先提交或回滚当前事务，再切换 Schema");
                if(options.schema.isEmpty()){active.db.reset();active.db=connectDatabase(profile);active.schema.clear();}
                else{try{applyQuerySchema(*active.db,profile,options.schema,cancel);active.schema=options.schema;}catch(...){active.db.reset();throw;}}
            }
            if(connected)connected();outcome.serverVersion=active.db->serverVersion();outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);active.db->setAutoCommit(options.autoCommit);active.autoCommit=options.autoCommit;
            auto publishCatalogChange=[&](bool rolledBack) {
                const auto state = active.db->transactionState();
                if(active.catalogChangesPending && (state==TransactionState::Idle || state==TransactionState::Unavailable)) {
                    outcome.catalogChanged|=!rolledBack;
                    active.catalogChangesPending=false;
                }
            };
            if(options.transaction!=TransactionAction::None) {
                if(options.transaction==TransactionAction::Commit && active.db->transactionState()==TransactionState::Failed)
                    throw std::runtime_error("事务已失败，请先回滚，不能提交");
                outcome.result=active.db->transaction(options.transaction,cancel);
                outcome.results<<outcome.result;
                if(outcome.result.error.isEmpty() && !outcome.result.cancelled)
                    publishCatalogChange(options.transaction==TransactionAction::Rollback);
            }
            else {
                bool rollbackScript = false;
                const auto rollback = qScopeGuard([&] {
                    if (!rollbackScript)
                        return;
                    try {
                        const auto state = active.db->transactionState();
                        if (state == TransactionState::Active || state == TransactionState::Failed) {
                            const auto result = active.db->transaction(TransactionAction::Rollback, cancellation());
                            outcome.scriptRolledBack = result.error.isEmpty() && !result.cancelled &&
                                active.db->transactionState() == TransactionState::Idle;
                            if (outcome.scriptRolledBack)
                                publishCatalogChange(true);
                        }
                    } catch (const std::exception &) {}
                    if (!outcome.scriptRolledBack)
                        outcome.result.executionUnknown = true;
                });
                if (options.atomicScript) {
                    if (active.db->transactionState() != TransactionState::Idle)
                        throw std::runtime_error("请结束当前事务后再执行 Agent SQL");
                    const auto began = active.db->transaction(TransactionAction::Begin, cancel);
                    rollbackScript = active.db->transactionState() == TransactionState::Active;
                    if (!rollbackScript || !began.error.isEmpty() || began.cancelled)
                        throw std::runtime_error(began.error.isEmpty() ? "无法建立 Agent SQL 事务" : began.error.toStdString());
                }
                qint64 remaining=limits.maxBytes;
                QString databaseLookup;
                if (options.trackSessionDatabase) {
                    if (isMySqlFamily(profile.driver)) databaseLookup = "SELECT DATABASE()";
                    else if (profile.driver == DatabaseKind::SQLServer) databaseLookup = "SELECT DB_NAME()";
                    else if (profile.driver==DatabaseKind::Snowflake) databaseLookup="SELECT CURRENT_DATABASE()";
                    else if (profile.driver==DatabaseKind::DatabricksSql) databaseLookup="SELECT current_catalog()";
                }
                bool usedDatabase = false;
                std::size_t previousByte = 0;
                int previousPosition = 0;
                for(std::size_t i=0;i<statements.size();++i){outcome.failedStatement=int(i);auto span=statements[i];auto original=sql::statementSource(std::string_view(bytes.constData(),bytes.size()),span,dialect);auto text=QString::fromUtf8(original.data(),int(original.size()));outcome.statements<<text.left(4096);
                    if(cancel->load()){outcome.result.cancelled=true;break;}
                    if(outcome.results.size()>=256 || remaining<128){outcome.result.error="本批结果已达到 256 个结果 / 总缓存上限，剩余语句尚未执行，请分批运行";break;}
                    auto words=sql::lex(text.toStdString(),dialect).tokens;QString first;for(auto t:words)if(t.kind!=sql::TokenKind::Comment){auto utf=text.toUtf8();first=QString::fromUtf8(utf.mid(t.begin,t.end-t.begin)).toUpper();break;}
                    if((first=="COMMIT" || first=="END") && active.db->transactionState()==TransactionState::Failed)throw std::runtime_error("事务已失败，请执行 ROLLBACK");
                    const bool control=QStringList{"BEGIN","START","COMMIT","ROLLBACK","SAVEPOINT","RELEASE","END"}.contains(first);
                    if(!options.autoCommit && !control && active.db->transactionState()==TransactionState::Idle){auto began=active.db->transaction(TransactionAction::Begin,cancel);if(!began.error.isEmpty())throw std::runtime_error(began.error.toStdString());}
                    const auto* analysis = i < std::size_t(outcome.analysis.statements.size()) ?
                        &outcome.analysis.statements[int(i)] : nullptr;
                    const bool explainedDdl = first == "EXPLAIN" && analysis &&
                        analysis->index == int(i) && analysis->explainCreatesObject;
                    const bool recoveredCatalog = profile.driver == DatabaseKind::TiDB &&
                        (first == "RECOVER" || first == "FLASHBACK");
                    const bool catalogShape = explainedDdl || recoveredCatalog ||
                        QStringList{"CREATE","ALTER","DROP","RENAME","COMMENT"}.contains(first);
                    if (explainedDdl && analysis->explainCreatesTemporaryObject)
                        outcome.sessionContextChanged = true;
                    const bool trackedUse = !databaseLookup.isEmpty() && first == "USE" && !span.compound;
                    const bool structure = catalogShape || (!trackedUse &&
                        QStringList{"TRUNCATE","GRANT","REVOKE","SET","USE","DO","CALL","EXEC","EXECUTE","DECLARE","DISCARD"}.contains(first));
                    if(structure && !outcome.metadataChanged){outcome.metadataChanged=true;if(structureChanged)structureChanged();}
                    if (!trackedUse && QStringList{"SET","USE","DECLARE","DISCARD","CALL","EXEC","EXECUTE","DO"}.contains(first))
                        outcome.sessionContextChanged = true;
                    if(first=="SELECT")for(auto token:words)if(token.kind==sql::TokenKind::Word && text.toUtf8().mid(token.begin,token.end-token.begin).toUpper()=="SET_CONFIG")outcome.sessionContextChanged=true;
                    if(first=="CREATE")for(auto token:words)if(token.kind==sql::TokenKind::Word){auto raw=text.toUtf8().mid(token.begin,token.end-token.begin).toUpper();if(raw=="TEMP" || raw=="TEMPORARY")outcome.sessionContextChanged=true;}
                    QueryLimits current=limits;current.maxBytes=remaining;QElapsedTimer statementTimer;statementTimer.start();++outcome.attemptedStatements;
                    QueryResult result;
                    const auto* bound = bindings.value(int(i));
                    if (options.traceStatements) {
                        const int begin = previousPosition + int(QString::fromUtf8(
                            bytes.constData() + previousByte, int(span.begin - previousByte)).size());
                        previousPosition = begin + int(text.size());
                        previousByte = span.begin + original.size();
                        int leadingSpace = 0;
                        while (leadingSpace < text.size() && text.at(leadingSpace).isSpace()) ++leadingSpace;
                        outcome.statementTrace << QueryStatementTrace{int(i), begin + leadingSpace, previousPosition,
                            queryTraceText(bound ? bound->sql : text)};
                    }
                    if (preview && i == 0 && !span.compound && (first == "SELECT" || first == "WITH")) {
                        result = active.db->executeWithPreview(bound ? bound->sql : text,
                            bound ? &bound->values : nullptr, current, cancel, preview);
                    } else if (bound) {
                        result = span.compound ? active.db->executeDefinition(bound->sql, current, cancel, bound->values)
                                               : active.db->executeBound(bound->sql, bound->values, current, cancel);
                    } else result = span.compound ? active.db->executeDefinition(text, current, cancel)
                                                  : active.db->execute(text, current, cancel);
                    result.elapsedMs=statementTimer.elapsed();auto more=std::move(result.moreResults);result.moreResults.clear();outcome.results<<result;outcome.result=result;remaining-=result.cachedBytes;
                    if(result.error.isEmpty() && !result.cancelled) {
                        if(profile.driver==DatabaseKind::Firebird && first=="SET")active.protectedSessionContext=true;
                        usedDatabase |= trackedUse;
                        active.catalogChangesPending|=catalogShape;
                        publishCatalogChange(first=="ROLLBACK");
                    }
                    for(auto extra:more){if(outcome.results.size()>=256 || extra.cachedBytes>remaining){outcome.result.truncated=true;break;}remaining-=extra.cachedBytes;outcome.results<<std::move(extra);}
                    ++outcome.executedStatements;if(!result.error.isEmpty() || result.cancelled)break;outcome.failedStatement=-1;
                    if (options.atomicScript && active.db->transactionState() != TransactionState::Active) {
                        outcome.result.error = "驱动提前结束了 Agent SQL 事务，已停止后续语句";
                        outcome.result.executionUnknown = true;
                        break;
                    }
                }
                if (options.atomicScript && !cancel->load() && !outcome.result.cancelled &&
                    !outcome.result.executionUnknown && outcome.result.error.isEmpty() &&
                    outcome.attemptedStatements == int(statements.size())) {
                    const auto commit = active.db->transaction(TransactionAction::Commit, cancel);
                    if (commit.error.isEmpty() && !commit.cancelled && !commit.executionUnknown &&
                        active.db->transactionState() == TransactionState::Idle) {
                        rollbackScript = false;
                        outcome.scriptCommitted = true;
                        publishCatalogChange(false);
                    } else {
                        outcome.result.error = commit.error.isEmpty() ? "无法确认 Agent SQL 事务提交" : commit.error;
                        outcome.result.cancelled |= commit.cancelled;
                        outcome.result.executionUnknown |= commit.executionUnknown;
                    }
                }
                if (usedDatabase) {
                    const bool readDatabase = !outcome.sessionContextChanged && !cancel->load();
                    outcome.sessionContextChanged = true;
                    if (readDatabase) {
                        try {
                            const auto context = active.db->execute(databaseLookup, QueryLimits{1, 4096, 1024}, cancel);
                            if (context.error.isEmpty() && !context.cancelled && !context.rows.isEmpty() &&
                                !context.rows.first().isEmpty())
                                outcome.sessionDatabase = context.rows.first().first().toString();
                        } catch (const std::exception&) {
                            // Keep the user's result if the separate lookup fails.
                        }
                    }
                }
            }
            outcome.transactionState=active.db->transactionState();
            const bool bigquery=profile.driver==DatabaseKind::BigQuery;
            const bool autocommitOnly=(profile.driver==DatabaseKind::CnosDb || profile.driver==DatabaseKind::IoTDb ||
                profile.driver==DatabaseKind::Tdengine) && outcome.transactionState==TransactionState::Unavailable;
            if (options.trackResultSource && (options.autoCommit || bigquery || autocommitOnly) && options.bindings.isEmpty() &&
                (outcome.transactionState == TransactionState::Idle || bigquery || autocommitOnly) && !outcome.sessionContextChanged &&
                !outcome.explained && !outcome.analyzedOnly && outcome.result.error.isEmpty() &&
                !outcome.result.cancelled && outcome.executedStatements == 1 &&
                outcome.statements.size() == 1 && outcome.results.size() == 1 &&
                !outcome.result.columns.isEmpty()) {
                auto sourceProfile=profile;
                if (bigquery && !options.schema.isEmpty())
                    sourceProfile.database=profile.database.section('.',0,0)+"."+options.schema;
                outcome.dataSource = queryDataSource(*active.db, sourceProfile, outcome.statements.front(), cancel, &outcome.result);
            }
            if(outcome.result.cancelled && profile.driver!=DatabaseKind::SQLite){sessions.erase(key);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Idle;}
        }catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());auto it=sessions.find(key);if(it!=sessions.end() && !it->second.db){sessions.erase(it);}else if(it!=sessions.end() && it->second.db){outcome.transactionState=it->second.db->transactionState();if(!it->second.db->healthy()){sessions.erase(it);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Unknown;}}}
        if(cancel->load() && !outcome.scriptCommitted){outcome.result.cancelled=true;if(profile.driver!=DatabaseKind::SQLite && sessions.erase(key)){outcome.sessionClosed=true;outcome.transactionState=TransactionState::Idle;}}
        if(!outcome.result.error.isEmpty() && outcome.failedStatement>=0)outcome.result.error=QString("第 %1 条语句失败：\n").arg(outcome.failedStatement+1)+outcome.result.error;
        outcome.result.elapsedMs=timer.elapsed();return outcome;
    }
};
namespace {
QString queryKey(const QString& profile,const QString& database,const QString& session){return profile+QChar(0x1f)+database+QChar(0x1f)+session;}
// Query analysis runs the bounded SQL parser before dispatching to the database.
// The default macOS worker stack is too small for unoptimized DDL parsing.
}
struct QueryLane {
    QThread thread;
    QueryWorker* worker=new QueryWorker;
    Cancellation token;
    QString profileId,database,sessionId;
    int count=0;
    bool busy=false,closing=false;
    QueryLane() {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName("quesail-query-session");
        thread.setStackSize(sql::compiler::workerStackBytes);
        thread.start();
    }
    ~QueryLane(){if(token)token->store(true);thread.quit();thread.wait();}
};
struct DataReadLane {
    QThread thread;
    QObject *worker = new QObject;
    std::unique_ptr<DataPageReader> reader;
    QTimer *idle = nullptr;

    DataReadLane() {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, [this] { reader.reset(); });
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName("quesail-data-page");
        thread.start();
    }

    ~DataReadLane() {
        thread.quit();
        thread.wait();
    }

    DataPageReader &pageReader() {
        if (!idle) {
            idle = new QTimer(worker);
            idle->setSingleShot(true);
            QObject::connect(idle, &QTimer::timeout, worker, [this] { reader.reset(); });
        }
        idle->start(60000);
        if (!reader)
            reader = std::make_unique<DataPageReader>();
        return *reader;
    }
};
// Collect idle attachments on their owning threads before Firebird DDL.
// Named query tabs use separate workers; none of their transactions may be lost.
void QueryService::prepareDefinitionSessions(const ConnectionProfile& p,std::function<void(QString)> operation) {
    if(p.driver!=DatabaseKind::Firebird) {
        QMetaObject::invokeMethod(worker_,[operation=std::move(operation)]{operation({});},Qt::QueuedConnection);return;
    }
    struct Preparation {int pending=0;QString error;std::function<void(QString)> operation;};
    auto state=std::make_shared<Preparation>();state->operation=std::move(operation);
    QVector<QPair<QString,QPointer<QueryWorker>>> workers{{QString{},worker_}};
    for(const auto& entry:queryLanes_)
        if(entry.second->profileId==p.id && entry.second->database==p.database && !entry.second->closing)
            workers<<qMakePair(entry.first,QPointer<QueryWorker>(entry.second->worker));
    const auto finish=[this,state](const QString& error) {
        if(state->error.isEmpty())state->error=error;
        if(--state->pending==0)QMetaObject::invokeMethod(worker_,[state]{state->operation(state->error);},Qt::QueuedConnection);
    };
    const auto release=[this,p,state,workers,finish] {
      state->pending=workers.size();for(const auto& lane:dataReadLanes_)if(lane)++state->pending;
      for(const auto& entry:workers) {
        auto worker=entry.second;const auto key=entry.first;
        if(!worker){finish({});continue;}
        if(!key.isEmpty()) {const auto found=queryLanes_.find(key);if(found==queryLanes_.end() || found->second->closing || found->second->worker!=worker.data()){finish({});continue;}}
        QMetaObject::invokeMethod(worker,[this,worker,p,key,finish] {
            QString error;try{worker->releaseFirebirdDefinitionSessions(p);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            const auto count=int(worker->sessions.size());const auto ids=worker->connectedProfiles();
            QMetaObject::invokeMethod(this,[this,key,count,ids,error,finish] {
                if(key.isEmpty())updateSessions(count,ids);
                else {const auto found=queryLanes_.find(key);if(found!=queryLanes_.end()){if(count)found->second->count=count;else queryLanes_.erase(found);}publishSessions();}
                finish(error);
            },Qt::QueuedConnection);
        },Qt::QueuedConnection);
      }
      for(const auto& entry:dataReadLanes_)if(auto* lane=entry.get())
        QMetaObject::invokeMethod(lane->worker,[this,lane,p,finish] {
            QString error;try{if(lane->reader)lane->reader->invalidate(p.id,p.database,true);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            QMetaObject::invokeMethod(this,[finish,error]{finish(error);},Qt::QueuedConnection);
        },Qt::QueuedConnection);
    };
    // Validate every tab before releasing any attachment or data reader.
    state->pending=workers.size();const auto cancel=cancellation_;
    const auto checked=[this,state,release](const QString& error) {
        if(state->error.isEmpty())state->error=error;
        if(--state->pending!=0)return;
        if(state->error.isEmpty())release();
        else QMetaObject::invokeMethod(worker_,[state]{state->operation(state->error);},Qt::QueuedConnection);
    };
    for(const auto& entry:workers) {
        auto worker=entry.second;if(!worker){checked({});continue;}
        QMetaObject::invokeMethod(worker,[this,worker,p,cancel,checked] {
            QString error;try{error=worker->checkFirebirdDefinitionChange(p,cancel);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            QMetaObject::invokeMethod(this,[checked,error]{checked(error);},Qt::QueuedConnection);
        },Qt::QueuedConnection);
    }
}
bool QueryService::busy()const{if(busy_ || !dataReads_.isEmpty())return true;for(const auto& entry:queryLanes_)if(entry.second->busy || entry.second->closing)return true;return false;}
bool QueryService::runQuery(const ConnectionProfile& profile,const QString& sql,QueryLimits limits,QueryExecutionOptions options){
    if(operationBusy())return false;int active=0;for(const auto& entry:queryLanes_)if(entry.second->busy)++active;if(active>=4)return false;
    const auto key=queryKey(profile.id,profile.database,options.sessionId);auto found=queryLanes_.find(key);
    if(found==queryLanes_.end()){
        if(queryLanes_.size()>=16)return false;auto lane=std::make_unique<QueryLane>();lane->profileId=profile.id;lane->database=profile.database;lane->sessionId=options.sessionId;found=queryLanes_.emplace(key,std::move(lane)).first;
    }
    auto* lane=found->second.get();if(lane->busy || lane->closing)return false;lane->busy=true;lane->token=cancellation();auto token=lane->token;
    QMetaObject::invokeMethod(lane->worker,[this,lane,key,profile,sql,limits,options,token]{
        // The GUI gets at most two pending deliveries per query. Once it
        // consumes a delivery, the next one resumes at the last sent row.
        auto deliverySlots = std::make_shared<QSemaphore>(2);
        qsizetype sentRows = 0;
        QElapsedTimer delivery;
        auto preview = [&](const QueryResult &partial) {
            if (token->load() ||
                (sentRows && partial.rows.size() - sentRows < 128 &&
                 delivery.elapsed() < 30) ||
                !deliverySlots->tryAcquire())
                return;
            const auto count = std::min<qsizetype>(128, partial.rows.size() - sentRows);
            QueryResult batch;
            batch.columns = partial.columns;
            batch.columnTypes = partial.columnTypes;
            batch.rows.reserve(int(count));
            for (qsizetype i = 0; i < count; ++i)
                batch.rows.push_back(partial.rows.at(sentRows + i));
            sentRows += count;
            delivery.start();
            QMetaObject::invokeMethod(this, [this, id = options.sessionId, token, deliverySlots,
                                           batch = std::move(batch)]() mutable {
                if (!token->load())
                    emit previewReady(id, std::move(batch));
                deliverySlots->release();
            }, Qt::QueuedConnection);
        };
        auto outcome = lane->worker->execute(profile, sql, limits, token, options,
            [this, lane, options] {
                const int count = lane->worker->sessions.size() + (options.explain ? 1 : 0);
                QMetaObject::invokeMethod(this, [this, lane, count] {
                    lane->count = count;
                    publishSessions();
                }, Qt::QueuedConnection);
            },
            [this, profile] {
                QMetaObject::invokeMethod(this, [this, profile] {
                    invalidateMetadata(profile.id, supportsVectorService(profile.driver) ? QString{} : profile.database);
                }, Qt::QueuedConnection);
            }, preview);
        const int count = lane->worker->sessions.size();
        QMetaObject::invokeMethod(this,[this,lane,key,count,outcome=std::move(outcome)]()mutable{
            lane->count=count;lane->busy=false;if(!count && !lane->closing)queryLanes_.erase(key);
            if (outcome.catalogChanged)
                invalidateDataReaders(outcome.profileId, outcome.database, false);
            publishSessions();emit completed(std::move(outcome));
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
void QueryService::closeQueryLanes(const QString& profileId,const QString* database,const QString* sessionId){
    for(auto& entry:queryLanes_){auto* lane=entry.second.get();if(lane->profileId!=profileId || (database && lane->database!=*database) || (sessionId && lane->sessionId!=*sessionId) || lane->closing)continue;
        lane->closing=true;if(lane->token)lane->token->store(true);const auto key=entry.first;
        QMetaObject::invokeMethod(lane->worker,[this,lane,key]{lane->worker->sessions.clear();QMetaObject::invokeMethod(this,[this,key]{queryLanes_.erase(key);publishSessions();},Qt::QueuedConnection);},Qt::QueuedConnection);
    }
}
void QueryService::cancelQuery(const QString& profileId,const QString& database,const QString& sessionId){auto it=queryLanes_.find(queryKey(profileId,database,sessionId));if(it!=queryLanes_.end() && it->second->token)it->second->token->store(true);}
void QueryService::publishSessions(){
    int count=metadataCount_;auto ids=metadataProfiles_;for(const auto& entry:queryLanes_)if(entry.second->count){count+=entry.second->count;if(!ids.contains(entry.second->profileId))ids<<entry.second->profileId;}
    sessionCount_=count;connectedProfiles_=ids;emit sessionCountChanged(count);emit connectionStatesChanged(ids);
}
QueryService::QueryService(QObject* parent) : QObject(parent), worker_(new QueryWorker), metadataWorker_(new QObject), metadataDiskWorker_(new QObject) {
    qRegisterMetaType<MetadataResult>();qRegisterMetaType<MetadataSnapshotPtr>();
    qRegisterMetaType<QVector<CatalogChildCount>>();
    qRegisterMetaType<MysqlEventResult>();
    qRegisterMetaType<ScheduledJobResult>();
    qRegisterMetaType<Db2TableMoveState>();
    qRegisterMetaType<Db2TableMoveResult>();
    qRegisterMetaType<SqlServerIndexedViewState>();
    qRegisterMetaType<CatalogObjectDetails>();qRegisterMetaType<CatalogObjectChangeResult>();qRegisterMetaType<CatalogBatchDropResult>();
    qRegisterMetaType<SourceDesignResult>();qRegisterMetaType<TableTaskResult>();qRegisterMetaType<NamespaceOptions>();qRegisterMetaType<NamespaceResult>();qRegisterMetaType<QueryOutcome>(); qRegisterMetaType<CatalogResult>(); qRegisterMetaType<TableDesignResult>();qRegisterMetaType<DataPageResult>();qRegisterMetaType<DataCommitResult>(); worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.setObjectName("quesail-catalog-worker");
    thread_.setStackSize(sql::compiler::workerStackBytes);
    thread_.start();
    metadataWorker_->moveToThread(&metadataThread_);
    connect(&metadataThread_, &QThread::finished, metadataWorker_, &QObject::deleteLater);
    metadataThread_.setObjectName("quesail-metadata-worker"); metadataThread_.start();
    metadataDiskWorker_->moveToThread(&metadataDiskThread_);
    connect(&metadataDiskThread_, &QThread::finished, metadataDiskWorker_, &QObject::deleteLater);
    metadataDiskThread_.setObjectName("quesail-metadata-disk");
    metadataDiskThread_.start();
}
QueryService::~QueryService() {
    if (metadataCancellation_)
        metadataCancellation_->store(true);
    cancel();
    metadataDiskThread_.quit();
    metadataThread_.quit();
    thread_.quit();
    metadataDiskThread_.wait();
    metadataThread_.wait();
    thread_.wait();
    for (auto &lane : dataReadLanes_)
        lane.reset();
    queryLanes_.clear();
}
bool QueryService::run(const ConnectionProfile& profile,const QString& sql,QueryLimits limits,QueryExecutionOptions options) {
    if(!options.sessionId.isEmpty())return runQuery(profile,sql,limits,options);
    if(busy())return false;
    busy_ = true; cancellation_ = cancellation(); auto token = cancellation_;
    QMetaObject::invokeMethod(worker_, [this, profile, sql, limits, token,options] {
        auto outcome = worker_->execute(profile,sql,limits,token,options,{},[this,profile]{QMetaObject::invokeMethod(this,[this,profile]{invalidateMetadata(profile.id,supportsVectorService(profile.driver) ? QString{} : profile.database);},Qt::QueuedConnection);});
        const int count = worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, count, ids, outcome = std::move(outcome)]() mutable {
            if (outcome.catalogChanged)
                invalidateDataReaders(outcome.profileId, outcome.database, false);
            busy_ = false; updateSessions(count,ids); emit completed(std::move(outcome));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
void QueryService::setMetadataCachePath(QString path) {
    if (metadataPath_ == path) return;
    metadataPath_ = std::move(path);
    pendingMetadataInvalidations_.clear();
}
bool QueryService::metadata(const ConnectionProfile& original,const QString& database,const QString& schema,QString requestId,bool refresh) {
    if(metadataPath_.isEmpty() || metadataLoads_>=8 || (refresh && (busy() || metadataRefreshing_)))return false;
    if(refresh){metadataRefreshing_=true;metadataCancellation_=cancellation();}
    auto token=refresh?metadataCancellation_:cancellation();auto profile=original;
    if (profile.driver==DatabaseKind::SparkSql || (canUseSparkObjectDialect(profile) && !database.isEmpty()))
        profile=scopeSparkCatalog(std::move(profile),database);
    else if (profile.driver==DatabaseKind::Kylin) {
        try { profile=scopeKylinProject(profile,database); }
        catch (const std::exception&) {
            if (refresh) metadataRefreshing_=false;
            return false;
        }
    } else if (profile.driver!=DatabaseKind::Kyuubi) profile.database=metadataDatabase(profile,database);
    const auto scope=profile.driver==DatabaseKind::Kyuubi ? database : profile.database;
    if(refresh){metadataProfileId_=profile.id;metadataDatabase_=scope;}
    if(refresh)invalidateMetadata(profile.id,scope,false);
    const auto epoch = metadataEpochs_.value(profile.id);
    const auto path = metadataPath_;
    const auto pending = pendingMetadataInvalidations_.constFind(profile.id);
    const bool invalidationPending = !refresh && pending != pendingMetadataInvalidations_.cend() &&
        (pending->contains(QString{}) || pending->contains(scope));
    ++metadataLoads_;
    // Catalog navigation must never queue behind a slow automatic metadata scan.
    // Each refresh owns a short-lived driver connection on this dedicated thread.
    QMetaObject::invokeMethod(refresh ? metadataWorker_ : metadataDiskWorker_,[this,profile,scope,schema=profile.driver==DatabaseKind::BigQuery && schema.isEmpty() ? original.database.section('.',1,1) : schema,requestId,refresh,token,epoch,path,invalidationPending]{
        const OperationTimer timing(refresh ? TimedOperation::RefreshMetadata : TimedOperation::LoadMetadataCache);
        MetadataResult result;result.fromDisk=!refresh;
        try {MetadataStore store(path);if(refresh){if(token->load())throw std::runtime_error("metadata refresh cancelled");auto db=connectDatabase(profile);auto collected=collectMetadata(*db,profile,schema,token);if(token->load())throw std::runtime_error("metadata refresh cancelled");store.replace(collected);result.snapshot=std::make_shared<const MetadataSnapshot>(std::move(collected));}else result.snapshot=store.load(metadataKey(profile,scope,schema), invalidationPending);}
        catch(const std::exception& e){result.error=QString::fromUtf8(e.what());}result.cancelled=token->load();if(result.cancelled){result.snapshot.reset();if(refresh)try{MetadataStore(path).invalidate(profile.id,scope);}catch(...){}}
        QMetaObject::invokeMethod(this,[this,profile,requestId,refresh,epoch,path,result]()mutable{
            --metadataLoads_;if(refresh){metadataRefreshing_=false;metadataProfileId_.clear();metadataDatabase_.clear();}
            if (metadataPath_ != path || metadataEpochs_.value(profile.id) != epoch) {
                result.snapshot.reset();
                result.superseded = !result.cancelled;
                result.error = "元数据刷新期间已失效，等待后台重试";
                if (refresh) {
                    QMetaObject::invokeMethod(metadataWorker_, [path, profile] {
                        try { MetadataStore(path).invalidate(profile.id); } catch (...) {}
                    }, Qt::QueuedConnection);
                }
            }
            emit metadataCompleted(requestId,result);
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
void QueryService::invalidateMetadata(const QString& id,const QString& database,bool dataChanged) {
    if (dataChanged)
        invalidateDataReaders(id, database, false);
    const auto epoch = ++metadataEpochs_[id];
    const auto path = metadataPath_;
    if (!path.isEmpty()) {
        // Disk reads run on a separate lane and may finish before this write.
        pendingMetadataInvalidations_[id][database] = epoch;
        QMetaObject::invokeMethod(metadataWorker_, [this, path, id, database, epoch] {
            try {
                MetadataStore(path).invalidate(id, database);
            } catch (const std::exception&) {
                return;
            }
            QMetaObject::invokeMethod(this, [this, path, id, database, epoch] {
                if (metadataPath_ != path) return;
                const auto scope = pendingMetadataInvalidations_.find(id);
                if (scope == pendingMetadataInvalidations_.end() || scope->value(database) != epoch) return;
                if (!database.isEmpty()) scope->remove(database);
                else {
                    for (auto entry = scope->begin(); entry != scope->end();) {
                        if (entry.value() <= epoch) entry = scope->erase(entry);
                        else ++entry;
                    }
                }
                if (scope->isEmpty()) pendingMetadataInvalidations_.erase(scope);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }
    emit metadataInvalidated(id, database);
}
void QueryService::removeMetadata(const QString& id) {
    invalidateMetadata(id);if(metadataPath_.isEmpty())return;const auto path=metadataPath_;
    QMetaObject::invokeMethod(metadataWorker_,[path,id]{try{MetadataStore(path).removeProfile(id);}catch(...){}},Qt::QueuedConnection);
}
namespace {
ConnectionProfile catalogProfile(ConnectionProfile profile, const CatalogNode &node) {
    if (profile.driver==DatabaseKind::Kylin) return scopeKylinProject(std::move(profile),node.database);
    if (usesTranswarpWarehouse(profile.driver) && !node.schema.isEmpty()) profile.database=node.schema;
    if (!node.database.isEmpty() && !isFileDatabase(profile.driver) && !usesSchemaAtConnection(profile.driver))
        profile.database = node.database;
    if (isInterSystems(profile.driver)) profile.advanced.initialSql.clear();
    if (isRedisFamily(profile.driver)) {
        profile.advanced.initialSql.clear();
        if (node.kind=="connection" && profile.driver==DatabaseKind::Redis) profile.database="0";
    }
    return profile;
}
}
bool QueryService::catalog(const ConnectionProfile& original, const CatalogNode& node, QString requestId,bool isolated) {
    if(busy_)return false;
    if (catalogCountCancellation_)
        catalogCountCancellation_->store(true);
    busy_ = true;catalogBusy_=true; cancellation_ = cancellation(); auto token = cancellation_;
    QMetaObject::invokeMethod(worker_, [this, original, node, requestId, token,isolated] {
        const OperationTimer timing(node.kind == "connection" ? TimedOperation::OpenConnection : TimedOperation::LoadCatalog);
        CatalogResult result;
        auto profile=original;
        try {
            profile=catalogProfile(original,node);
            if (token->load()) result.cancelled = true;
            else {
                auto fresh=isolated?connectDatabase(profile):std::unique_ptr<Database>{};
                auto& db=isolated?*fresh:*worker_->session(profile).db;
                result = loadCatalog(db, profile, node, token);
                result.serverVersion=db.serverVersion(); result.detectedVersion=detectVersion(profile.driver,result.serverVersion);
            }
        } catch (const std::exception& e) { result.error = QString::fromUtf8(e.what()); if(!isolated)worker_->sessions.erase(profile.id+QChar(0x1f)+profile.database); }
        if (token->load()) { result.cancelled = true; result.nodes.clear(); if(!isolated)worker_->sessions.erase(profile.id+QChar(0x1f)+profile.database); }
        const int count = worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, requestId, count, ids, result=std::move(result)]() mutable {
            busy_=false;catalogBusy_=false; updateSessions(count,ids); emit catalogCompleted(requestId, std::move(result));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::catalogCounts(const ConnectionProfile &original, const QVector<CatalogNode> &folders,
                                 bool showSystemObjects, QString requestId, const Cancellation &token) {
    if (busy_ || catalogCountCancellation_ || folders.isEmpty() || !isConnected(original.id))
        return false;
    ConnectionProfile profile;
    try { profile=catalogProfile(original,folders.first()); }
    catch (const std::exception&) { return false; }
    catalogCountCancellation_ = token;
    QMetaObject::invokeMethod(worker_, [this, profile = std::move(profile), folders,
                                     showSystemObjects, requestId = std::move(requestId), token] {
        QVector<CatalogChildCount> counts;
        const auto key = profile.id + QChar(0x1f) + profile.database;
        const auto session = worker_->sessions.find(key);
        // Prefetch uses the catalog session that already opened the parent.
        if (!token->load() && session != worker_->sessions.end() && session->second.db)
            counts = countCatalogChildren(*session->second.db, profile, folders, showSystemObjects, token);
        QMetaObject::invokeMethod(this, [this, requestId, counts = std::move(counts)] {
            catalogCountCancellation_.reset();
            emit catalogCountsCompleted(requestId, counts);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

void QueryService::disconnectProfile(const QString& id) {
    invalidateDataReaders(id, {}, true);
    if(metadataRefreshing_ && metadataProfileId_==id && metadataCancellation_)metadataCancellation_->store(true);
    closeQueryLanes(id);
    QMetaObject::invokeMethod(worker_, [this,id] {
        worker_->disconnectProfile(id); const int count=worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this,[this,count,ids] { updateSessions(count,ids); },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
bool QueryService::tableDefinition(const ConnectionProfile &profile, const CatalogNode &node, QString id) {
    Cancellation token;
    auto *lane = beginRead(profile, id, token);
    if (!lane)
        return false;
    QMetaObject::invokeMethod(lane->worker, [this, profile, node, id, token] {
        const OperationTimer timing(TimedOperation::ReadTableDefinition);
        TableDesignResult result;
        if (!token->load()) {
            try {
                auto target=profile;
                if (target.driver==DatabaseKind::Snowflake || target.driver==DatabaseKind::DatabricksSql) {
                    target.database=node.database;
                    target.advanced.initialSql.clear();
                } else if (isInterSystems(target.driver)) {
                    target=scopeDatabase(target,node);
                    target.advanced.initialSql.clear();
                } else if (isGenericJdbc(target.driver)) {
                    target.advanced.initialSql.clear();
                }
                auto db = connectDatabase(target);
                result.definition = readTableDefinition(*db, target, node, token);
            } catch (const std::exception &error) {
                result.error = QString::fromUtf8(error.what());
            }
        }
        QMetaObject::invokeMethod(this, [this, id, token, result = std::move(result)]() mutable {
            dataReads_.remove(id);
            if (token->load()) {
                result = {};
                result.cancelled = true;
            }
            emit tableDesignCompleted(id, std::move(result));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::saveTable(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after,QString id) {
    if(busy())return false;invalidateMetadata(p.id,p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,before,after,id,token]{
        const OperationTimer timing(TimedOperation::SaveTableDefinition);
        auto result=applyTableChanges(p,before,after,token);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit tableDesignCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
void QueryService::disconnectDatabase(const QString& id,const QString& database) {
    invalidateDataReaders(id, database, true);
    if(metadataRefreshing_ && metadataProfileId_==id && metadataDatabase_==database && metadataCancellation_)metadataCancellation_->store(true);
    closeQueryLanes(id,&database);
    QMetaObject::invokeMethod(worker_,[this,id,database]{
        const auto prefix=id+QChar(0x1f)+database;for(auto it=worker_->sessions.begin();it!=worker_->sessions.end();)if(it->first==prefix || it->first.startsWith(prefix+QChar(0x1f)))it=worker_->sessions.erase(it);else ++it; const int count=worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this,[this,count,ids]{updateSessions(count,ids);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
void QueryService::cancelRead(const QString &id) {
    const auto request = dataReads_.constFind(id);
    if (request != dataReads_.cend())
        request->token->store(true);
}

void QueryService::invalidateDataReaders(const QString &profileId, const QString &database, bool disconnect) {
    for (const auto &request : std::as_const(dataReads_))
        if (request.profileId == profileId && (database.isEmpty() || request.database == database))
            request.token->store(true);
    for (auto &entry : dataReadLanes_)
        if (auto *lane = entry.get())
            QMetaObject::invokeMethod(lane->worker, [lane, profileId, database, disconnect] {
                if (lane->reader)
                    lane->reader->invalidate(profileId, database, disconnect);
            }, Qt::QueuedConnection);
}

DataReadLane *QueryService::beginRead(const ConnectionProfile &profile, const QString &id, Cancellation &token) {
    if (operationBusy() || dataReads_.size() >= 8 || dataReads_.contains(id))
        return nullptr;
    auto &entry = dataReadLanes_[qHash(queryKey(profile.id, profile.database, {})) % dataReadLanes_.size()];
    if (!entry)
        entry = std::make_unique<DataReadLane>();
    token = cancellation();
    dataReads_.insert(id, {profile.id, profile.database, token});
    return entry.get();
}

bool QueryService::dataPage(const ConnectionProfile &profile, const DataPageRequest &request, QString id) {
    Cancellation token;
    auto *lane = beginRead(profile, id, token);
    if (!lane)
        return false;
    QMetaObject::invokeMethod(lane->worker, [this, lane, profile, request, id, token] {
        const OperationTimer timing(TimedOperation::ReadTableData);
        auto result = lane->pageReader().read(profile, request, token);
        QMetaObject::invokeMethod(this, [this, id, token, result = std::move(result)]() mutable {
            dataReads_.remove(id);
            if (token->load()) {
                result = {};
                result.cancelled = true;
            }
            emit dataPageCompleted(id, std::move(result));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::commitData(const ConnectionProfile& p,const TableDefinition& schema,const QVector<DataRowChange>& changes,QString id) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,schema,changes,id,token]{
        const OperationTimer timing(TimedOperation::SaveTableData);
        auto result=commitDataChanges(p,schema,changes,token);QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit dataCommitCompleted(id,result);},Qt::QueuedConnection);},Qt::QueuedConnection);return true;
}
void QueryService::updateSessions(int count,const QStringList& ids) {
    metadataCount_=count;metadataProfiles_=ids;publishSessions();
}
void QueryService::disconnectSession(const QString& id,const QString& database,const QString& sessionId){
    if(!sessionId.isEmpty()){closeQueryLanes(id,&database,&sessionId);return;}
    QMetaObject::invokeMethod(worker_,[this,id,database,sessionId]{worker_->sessions.erase(id+QChar(0x1f)+database+(sessionId.isEmpty()?QString{}:QChar(0x1f)+sessionId));auto count=worker_->sessions.size();auto ids=worker_->connectedProfiles();QMetaObject::invokeMethod(this,[this,count,ids]{updateSessions(count,ids);},Qt::QueuedConnection);},Qt::QueuedConnection);
}
bool QueryService::objectDetails(const ConnectionProfile& profile, const CatalogNode& node, QString id, bool indexTablespace) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token, indexTablespace] {
        const OperationTimer timing(TimedOperation::ReadSourceDefinition);
        CatalogObjectDetails result;
        try {
            auto connection = profile.driver==DatabaseKind::Kylin ? scopeKylinProject(profile,node.database) : profile;
            if (indexTablespace) connection.advanced.initialSql.clear();
            if (isInterSystems(profile.driver)) {
                connection=scopeDatabase(profile,node);
                connection.advanced.initialSql.clear();
            }
            if (profile.driver==DatabaseKind::Neo4j && node.kind=="database") {
                connection.database="system";
                connection.advanced.initialSql.clear();
            }
            auto db = connectDatabase(connection);
            result = indexTablespace ? readIndexTablespaceSettings(*db, profile, node, token)
                                    : readCatalogObjectDetails(*db, connection, node, token);
        } catch (const std::exception& error) {
            result.error = QString::fromUtf8(error.what());
        }
        result.cancelled = token->load();
        QMetaObject::invokeMethod(this, [this, id, result = std::move(result)] {
            busy_ = false;
            emit objectDetailsCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeObject(const ConnectionProfile& profile, const CatalogNode& node,
                                CatalogObjectChange change, QString id, const QString& newName) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    prepareDefinitionSessions(profile, [this, profile, node, change, id, token, newName](QString sessionError) {
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        CatalogObjectChangeResult result;
        result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=changeCatalogObject(profile,node,change,token,newName);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool QueryService::dropObjects(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                               bool cascade, QString id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    prepareDefinitionSessions(profile, [this, profile, nodes, cascade, id, token](QString sessionError) {
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        CatalogBatchDropResult result;
        result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=dropCatalogBatch(profile,nodes,cascade,{token,{}});
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (!result.removed.isEmpty() || result.cancelled || !result.error.isEmpty())
                invalidateMetadata(profile.id, profile.database);
            emit objectBatchDropCompleted(id, result);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool QueryService::sourceDefinition(const ConnectionProfile& p,const CatalogNode& node,QString id){
    if(busy())return false;busy_=true;cancellation_=cancellation();auto token=cancellation_;QMetaObject::invokeMethod(worker_,[this,p,node,id,token]{
        const OperationTimer timing(TimedOperation::ReadSourceDefinition);
        SourceDesignResult result;
        try {
            auto target=p;
            if (isInterSystems(p.driver)) {
                target=scopeDatabase(p,node);
                target.advanced.initialSql.clear();
            } else if (isGenericJdbc(p.driver)) {
                target.advanced.initialSql.clear();
            }
            auto db=connectDatabase(target);
            result.definition=readSourceDefinition(*db,target,node,token);
        } catch(const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
        }
        result.cancelled=token->load();
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit sourceDesignCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
    return true;
}
bool QueryService::saveSource(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& node,const QString& sql,bool remove,QString id){
    if(busy())return false;invalidateMetadata(p.id,p.database);busy_=true;cancellation_=cancellation();auto token=cancellation_;prepareDefinitionSessions(p,[this,p,before,node,sql,remove,id,token](QString sessionError){
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        SourceDesignResult result;result.definition=before;result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=applySourceChanges(p,before,node,sql,remove,token);QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit sourceDesignCompleted(id,result);},Qt::QueuedConnection);});return true;
}
bool QueryService::submitMysqlEvent(const ConnectionProfile &profile, const QString &requestId, bool writing,
                                    std::function<MysqlEventDefinition(Database &, const Cancellation &)> operation) {
    if (busy())
        return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, requestId, writing, token, operation = std::move(operation)] {
        const OperationTimer timing(writing ? TimedOperation::SaveSourceDefinition : TimedOperation::ReadSourceDefinition);
        MysqlEventResult result;
        try {
            if (!token->load()) {
                auto connection = profile;
                if (connection.driver == DatabaseKind::Dolt) connection.advanced.initialSql.clear();
                auto database = connectDatabase(connection);
                result.definition = operation(*database, token);
            }
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        result.cancelled = token->load();
        QMetaObject::invokeMethod(this, [this, profile, requestId, writing, result = std::move(result)] {
            busy_ = false;
            if (writing && result.error.isEmpty() && !result.cancelled)
                invalidateMetadata(profile.id, profile.database);
            emit mysqlEventCompleted(requestId, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::readMysqlEvent(const ConnectionProfile &profile, const QString &name, QString requestId,
                                  const QString &schema) {
    return submitMysqlEvent(profile, requestId, false, [profile, name, schema](Database &db, const Cancellation &token) {
        return quesail::readMysqlEvent(db, profile, name, token, schema);
    });
}

bool QueryService::saveMysqlEvent(const ConnectionProfile &profile, const MysqlEventDefinition &before,
                                 const MysqlEventDraft &draft, QString requestId) {
    return submitMysqlEvent(profile, requestId, true, [profile, before, draft](Database &db, const Cancellation &token) {
        quesail::saveMysqlEvent(db, profile, before, draft, token);
        return before;
    });
}

bool QueryService::scheduledJobs(const ConnectionProfile &profile, const ScheduledJobRequest &request,
                                 QString requestId) {
    if (busy())
        return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, request, requestId, token] {
        ScheduledJobResult result;
        try {
            if (!token->load()) {
                auto database = connectDatabase(profile);
                result = runScheduledJobRequest(*database, profile, request, token);
            }
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        result.cancelled = token->load();
        QMetaObject::invokeMethod(this, [this, requestId, result = std::move(result)] {
            busy_ = false;
            emit scheduledJobsCompleted(requestId, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::testConnection(const ConnectionProfile& profile,QString requestId) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,profile,requestId,token]{
        QueryOutcome outcome;QElapsedTimer timer;timer.start();
        try {
            if(token->load())outcome.result.cancelled=true;
            else if (profile.driver == DatabaseKind::Ssh) {
                const auto session = openSshSession(profile, token);
                outcome.serverVersion = session->serverBanner();
            } else {
                auto db=connectDatabase(profile);
                outcome.serverVersion=db->serverVersion();outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);
                QueryLimits limits;limits.maxRows=1;limits.maxBytes=1024;
                QString probe = "SELECT 1";
                if (profile.driver == DatabaseKind::QuestDb) probe = "SELECT build()";
                else if (profile.driver == DatabaseKind::ManticoreSearch) probe = "SHOW STATUS LIKE 'version'";
                else if (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng) probe = "SELECT 1 FROM dual";
                else if (profile.driver == DatabaseKind::Db2) probe = "VALUES 1";
                else if (isRedisFamily(profile.driver)) probe = "PING";
                else if (isHttpMetadataService(profile.driver) || profile.driver==DatabaseKind::Mqtt || profile.driver==DatabaseKind::Nats) probe = R"({"operation":"info"})";
                else if (profile.driver == DatabaseKind::Neo4j) probe = "RETURN 1";
                else if (profile.driver == DatabaseKind::NebulaGraph) probe = "YIELD 1";
                else if (isMongoFamily(profile.driver)) probe = R"({"ping":1})";
                else if (profile.driver == DatabaseKind::RabbitMq) probe = R"({"resource":"overview"})";
                else if (isEtcd(profile.driver) || profile.driver == DatabaseKind::Kafka)
                    probe = R"({"operation":"status"})";
                else if (profile.driver == DatabaseKind::RocketMq) probe = R"({"op":"status"})";
                else if (profile.driver == DatabaseKind::ZooKeeper)
                    probe = R"({"operation":"stat"})";
                if (!isManualJdbc(profile.driver)) outcome.result=db->execute(probe,limits,token);
                if (profile.driver == DatabaseKind::QuestDb && outcome.result.error.isEmpty() && !outcome.result.rows.isEmpty())
                    outcome.serverVersion=outcome.result.rows.first().value(0).toString();
            }
        }catch(const SshHostKeyError& e){outcome.result.error=QString::fromUtf8(e.what());outcome.sshHostKey=e.publicKey;outcome.sshFingerprint=e.fingerprint;outcome.sshHostKeyMismatch=e.mismatch;outcome.sshHostKeyHop=e.hop;}catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());}
        outcome.result.cancelled=outcome.result.cancelled || token->load();outcome.result.elapsedMs=timer.elapsed();
        recordOperationTiming(TimedOperation::TestConnection, outcome.result.elapsedMs);
        QMetaObject::invokeMethod(this,[this,requestId,outcome]{busy_=false;emit connectionTestCompleted(requestId,outcome);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::tableTask(const ConnectionProfile& p,const TableTask& task,QString id) {
    if (busy()) return false;
    const bool readOnlyPreview = task.action == TableAction::GenerateData && task.generation.preview;
    if (tableActionWrites(task.action) && !readOnlyPreview) invalidateMetadata(p.id,p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,task,id,token]{
        auto result = runTableTask(p, task, token, [this, id](qint64 done, qint64 total) {
            QMetaObject::invokeMethod(this, [this, id, done, total] { emit tableTaskProgress(id, done, total); },
                                      Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit tableTaskCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::namespaceOptions(const ConnectionProfile& p, NamespaceKind kind, QString id, const QString& keyspace) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,kind,id,token,keyspace]{
        auto result=loadNamespaceOptions(p,kind,token,keyspace);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceOptionsCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::createNamespace(const ConnectionProfile& p,const NamespaceDraft& draft,QString id) {
    if(busy())return false;
    invalidateMetadata(p.id,isCqlFamily(p.driver) || isMongoFamily(p.driver) ? QString{} : p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,draft,id,token]{
        auto result=quesail::createNamespace(p,draft,token);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::changeCqlIndex(const ConnectionProfile& profile, const CatalogNode& node,
                                  const CqlIndexRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlIndex(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeCqlTable(const ConnectionProfile& profile, const CatalogNode& node,
                                  const CqlTableRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlTable(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeCqlView(const ConnectionProfile& profile, const CatalogNode& node,
                                 const CqlViewRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlView(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeTablespace(const ConnectionProfile& profile, const CatalogNode& node,
                                    const TablespaceRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyTablespace(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::inspectInnoDbTransport(const ConnectionProfile& profile, const CatalogNode& node,
                                         const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token] {
        auto state = readInnoDbTransportState(profile, node, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit innoDbTransportInspected(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeInnoDbTransport(const ConnectionProfile& profile, const CatalogNode& node,
                                        InnoDbTransportAction action, const InnoDbTransportState& state,
                                        const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, action, state, id, token] {
        const auto result = applyInnoDbTransport(profile, node, action, state, token);
        QMetaObject::invokeMethod(this, [this, id, profile, node, result] {
            busy_ = false;
            if (result.submitted) invalidateMetadata(profile.id, node.database);
            emit innoDbTransportCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::db2TableMoveState(const ConnectionProfile& profile, const CatalogNode& node, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token] {
        auto state = readDb2TableMove(profile, node, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit db2TableMoveStateCompleted(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeDb2TablePlacement(const ConnectionProfile& profile, const CatalogNode& node,
                                           const Db2TableMoveRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = moveDb2Table(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.submitted) invalidateMetadata(profile.id, profile.database);
            emit db2TableMoveCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::inspectIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                      const QString& select, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, select, id, token] {
        auto state = inspectSqlServerIndexedView(profile, node, select, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit indexedViewInspectionCompleted(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::createIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                     const SqlServerIndexedViewDraft& draft, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, draft, id, token] {
        const auto result = createSqlServerIndexedView(profile, node, draft, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeDb2Mqt(const ConnectionProfile& profile, const CatalogNode& node,
                               const Db2MqtRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyDb2Mqt(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::dropNamespace(const ConnectionProfile& p,NamespaceKind kind,const QString& name,
                                 QString id,bool cascade,const QString& expectedIdentity) {
    if(busy())return false;
    invalidateMetadata(p.id,isCqlFamily(p.driver) ? QString{} : kind==NamespaceKind::Database?name:p.database);
    busy_=true;
    cancellation_=cancellation();
    auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,kind,name,id,token,cascade,expectedIdentity]{
        auto result=quesail::dropNamespace(p,kind,name,token,cascade,expectedIdentity);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
    return true;
}
void QueryService::cancel() {
    if (catalogCountCancellation_)
        catalogCountCancellation_->store(true);
    for (const auto &read : std::as_const(dataReads_)) read.token->store(true);if(cancellation_)cancellation_->store(true);for(auto& entry:queryLanes_)if(entry.second->token)entry.second->token->store(true);}
}

void quesail::QueryService::cancelCatalog(){if(catalogBusy_ && cancellation_)cancellation_->store(true);}
