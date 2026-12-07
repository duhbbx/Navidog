#pragma once
#include "types.hpp"
#include "catalog.hpp"
#include "table_design.hpp"
#include "data_edit.hpp"
#include "namespace_design.hpp"
#include "tablespaces.hpp"
#include "innodb_tablespace_transport.hpp"
#include "table_actions.hpp"
#include "source_design.hpp"
#include "object_management.hpp"
#include "metadata_cache.hpp"
#include "mysql_event_design.hpp"
#include "scheduled_jobs.hpp"
#include "sqlserver_indexed_views.hpp"
#include <QHash>
#include <QObject>
#include <QThread>
#include <map>
#include <array>

namespace quesail {
struct CqlIndexRequest;
struct CqlViewRequest;
struct CqlTableRequest;
struct Db2MqtRequest;
class QueryWorker;
struct QueryLane;
struct DataReadLane;
class QueryService final : public QObject {
    Q_OBJECT
public:
    explicit QueryService(QObject* parent = nullptr);
    ~QueryService() override;
    bool run(const ConnectionProfile&, const QString&, QueryLimits = {},QueryExecutionOptions = {});
    void setMetadataCachePath(QString path);
    bool metadata(const ConnectionProfile&,const QString& database,const QString& schema,QString requestId,bool refresh);
    void invalidateMetadata(const QString& profileId,const QString& database={}, bool dataChanged=true);
    void removeMetadata(const QString& profileId);
    bool catalog(const ConnectionProfile&, const CatalogNode&, QString requestId,bool isolated=false);
    bool catalogCounts(const ConnectionProfile &, const QVector<CatalogNode> &, bool showSystemObjects,
                       QString requestId, const Cancellation &);
    bool tableDefinition(const ConnectionProfile&,const CatalogNode&,QString requestId);
    bool saveTable(const ConnectionProfile&,const TableDefinition&,const TableDefinition&,QString requestId);
    bool dataPage(const ConnectionProfile&,const DataPageRequest&,QString requestId);
    bool commitData(const ConnectionProfile&,const TableDefinition&,const QVector<DataRowChange>&,QString requestId);
    bool objectDetails(const ConnectionProfile&, const CatalogNode&, QString requestId, bool indexTablespace = false);
    bool changeObject(const ConnectionProfile&, const CatalogNode&, CatalogObjectChange, QString requestId, const QString& newName = {});
    bool dropObjects(const ConnectionProfile&, const QVector<CatalogNode>&, bool cascade, QString requestId);
    bool sourceDefinition(const ConnectionProfile&,const CatalogNode&,QString requestId);
    bool saveSource(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool remove,QString requestId);
    bool readMysqlEvent(const ConnectionProfile &, const QString &name, QString requestId, const QString &schema = {});
    bool saveMysqlEvent(const ConnectionProfile &, const MysqlEventDefinition &, const MysqlEventDraft &, QString requestId);
    bool scheduledJobs(const ConnectionProfile &, const ScheduledJobRequest &, QString requestId);
    bool testConnection(const ConnectionProfile&, QString requestId);
    bool tableTask(const ConnectionProfile&,const TableTask&,QString requestId);
    bool namespaceOptions(const ConnectionProfile&, NamespaceKind, QString requestId, const QString& keyspace = {});
    bool createNamespace(const ConnectionProfile&,const NamespaceDraft&,QString requestId);
    bool changeCqlIndex(const ConnectionProfile&, const CatalogNode&, const CqlIndexRequest&, const QString& requestId);
    bool changeCqlTable(const ConnectionProfile&, const CatalogNode&, const CqlTableRequest&, const QString& requestId);
    bool changeCqlView(const ConnectionProfile&, const CatalogNode&, const CqlViewRequest&, const QString& requestId);
    bool changeTablespace(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&, const QString& requestId);
    bool inspectInnoDbTransport(const ConnectionProfile&, const CatalogNode&, const QString& requestId);
    bool changeInnoDbTransport(const ConnectionProfile&, const CatalogNode&, InnoDbTransportAction,
                              const InnoDbTransportState&, const QString& requestId);
    bool db2TableMoveState(const ConnectionProfile&, const CatalogNode&, const QString& requestId);
    bool changeDb2TablePlacement(const ConnectionProfile&, const CatalogNode&, const Db2TableMoveRequest&, const QString& requestId);
    bool inspectIndexedView(const ConnectionProfile&, const CatalogNode&, const QString& select, const QString& requestId);
    bool createIndexedView(const ConnectionProfile&, const CatalogNode&, const SqlServerIndexedViewDraft&, const QString& requestId);
    bool changeDb2Mqt(const ConnectionProfile&, const CatalogNode&, const Db2MqtRequest&, const QString& requestId);
    bool dropNamespace(const ConnectionProfile&,NamespaceKind,const QString& name,QString requestId,bool cascade=false,const QString& expectedIdentity={});
    bool isConnected(const QString& id) const { return connectedProfiles_.contains(id); }
    void disconnectProfile(const QString& id);
    void disconnectDatabase(const QString& id,const QString& database);
    void disconnectSession(const QString& id,const QString& database,const QString& sessionId);
    void cancel();
    void cancelCatalog();
    void cancelRead(const QString &requestId);
    void cancelOperation() { if (cancellation_) cancellation_->store(true); }
    void cancelQuery(const QString& profileId,const QString& database,const QString& sessionId);
    int sessionCount() const { return sessionCount_; }
    bool busy() const;
    bool operationBusy() const { return busy_ && !catalogBusy_; }
    bool catalogBusy() const { return catalogBusy_; }
signals:
    void completed(quesail::QueryOutcome outcome);
    void previewReady(QString sessionId, quesail::QueryResult batch);
    void metadataCompleted(QString requestId,quesail::MetadataResult result);
    void metadataInvalidated(QString profileId,QString database);
    void catalogCompleted(QString requestId, quesail::CatalogResult result);
    void catalogCountsCompleted(const QString &requestId, const QVector<quesail::CatalogChildCount> &counts);
    void sessionCountChanged(int count);
    void connectionStatesChanged(QStringList profileIds);
    void connectionTestCompleted(QString requestId, quesail::QueryOutcome result);
    void namespaceOptionsCompleted(QString requestId,quesail::NamespaceOptions result);
    void tableTaskCompleted(QString requestId,quesail::TableTaskResult result);
    void tableTaskProgress(QString requestId, qint64 done, qint64 total);
    void namespaceCompleted(QString requestId,quesail::NamespaceResult result);
    void tableDesignCompleted(QString requestId,quesail::TableDesignResult result);
    void objectDetailsCompleted(QString requestId, quesail::CatalogObjectDetails);
    void objectChangeCompleted(QString requestId, quesail::CatalogObjectChangeResult);
    void innoDbTransportInspected(QString requestId, quesail::InnoDbTransportState);
    void innoDbTransportCompleted(QString requestId, quesail::InnoDbTransportResult);
    void db2TableMoveStateCompleted(QString requestId, quesail::Db2TableMoveState);
    void db2TableMoveCompleted(QString requestId, quesail::Db2TableMoveResult);
    void indexedViewInspectionCompleted(QString requestId, quesail::SqlServerIndexedViewState);
    void objectBatchDropCompleted(QString requestId, quesail::CatalogBatchDropResult);
    void sourceDesignCompleted(QString requestId,quesail::SourceDesignResult result);
    void mysqlEventCompleted(QString requestId, quesail::MysqlEventResult result);
    void scheduledJobsCompleted(QString requestId, quesail::ScheduledJobResult result);
    void dataPageCompleted(QString requestId,quesail::DataPageResult result);
    void dataCommitCompleted(QString requestId,quesail::DataCommitResult result);
private:
    QString metadataPath_;
    QHash<QString,quint64> metadataEpochs_;
    QHash<QString, QHash<QString, quint64>> pendingMetadataInvalidations_;
    int metadataLoads_=0;
    QThread thread_;
    QueryWorker* worker_;
    QThread metadataThread_;
    QObject* metadataWorker_;
    QThread metadataDiskThread_;
    QObject* metadataDiskWorker_;
    struct DataRead {
        QString profileId, database;
        Cancellation token;
    };
    std::array<std::unique_ptr<DataReadLane>, 2> dataReadLanes_;
    QHash<QString, DataRead> dataReads_;
    DataReadLane *beginRead(const ConnectionProfile &, const QString &id, Cancellation &);
    void invalidateDataReaders(const QString &profileId, const QString &database, bool disconnect);
    Cancellation cancellation_;
    Cancellation catalogCountCancellation_;
    bool busy_ = false;
    bool catalogBusy_ = false;
    bool metadataRefreshing_=false;
    Cancellation metadataCancellation_;
    QString metadataProfileId_,metadataDatabase_;
    int sessionCount_ = 0;
    QStringList connectedProfiles_;
    int metadataCount_=0;
    QStringList metadataProfiles_;
    std::map<QString,std::unique_ptr<QueryLane>> queryLanes_;
    bool runQuery(const ConnectionProfile&,const QString&,QueryLimits,QueryExecutionOptions);
    bool submitMysqlEvent(const ConnectionProfile &, const QString &requestId, bool writing,
                          std::function<MysqlEventDefinition(Database &, const Cancellation &)>);
    void closeQueryLanes(const QString& profileId,const QString* database=nullptr,const QString* sessionId=nullptr);
    void prepareDefinitionSessions(const ConnectionProfile&, std::function<void(QString)>);
    void publishSessions();
    void updateSessions(int count, const QStringList& ids);
};
}
