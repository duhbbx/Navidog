#pragma once
#include "application_settings.hpp"
#include "workspace_tabs.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/statement_templates.hpp"
#include <QJsonObject>
#include <QMainWindow>
#include <QIcon>
#include <QPointer>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace quesail::ui { class TaskCenter; }
namespace quesail {
enum class Db2MqtAction;
enum class CqlTableAction;
}
class ApplicationHelp;
class AiAssistant;
class QSplitter;
class AgentMcpRuntime;
class ConnectionController;
class EditorSqlTools;
class MetadataController;
class QuerySessionController;
class NavigationPane;
class NamespaceDropDialog;
class QuerySnippetController;
class QTreeWidgetItem;
class QComboBox;
class QToolButton;
class QLabel;
class QAction;
class QMenu;
class QCloseEvent;
class QPaintEvent;
class QueryPane;
class SshPane;
enum class QueryContextPart;
class TablePane;
class DataPane;
class WorkspacePane;
class RedisBrowserPane;
class RedisConsolePane;
class SourcePane;
class PackageSplitPane;
class SqlEditor;
class ObjectsPane;
class StartupTiming;
class ErPane;
class QThread;
class QTimer;
namespace quesail::ui {
class QuickEntryBar;
}
class MySqlAccountsPane;
class ServerAccountsPane;
class EventEditorPane;
class ScheduledJobsPane;
class MainWindow final : public QMainWindow {
    Q_OBJECT
  public:
    explicit MainWindow(const QString &dataDirectory, QWidget *parent = nullptr,
                        StartupTiming *startup = nullptr, bool autoConnectOnStartup = true);
    ~MainWindow() override;
    void runCurrent();
    bool openAgentTarget(const QJsonObject &request);
    QJsonObject runAgentConnectionAction(const QString &name, const QJsonObject &arguments);
    void analyzeCurrent();
    void scheduleUpdateCheck();
    bool restoredSession() const { return restoredSession_; }
  signals:
    void queryFinished();

  private:
    ApplicationSettings preferences_;
    quesail::ProfileStore store_;
    QVector<quesail::ConnectionProfile> profiles_;
    quesail::QueryService service_;
    quesail::BackgroundTasks* tasks_;
    quesail::ui::TaskCenter* taskCenter_;
    std::unique_ptr<MetadataController> metadata_;
    AiAssistant *aiAssistant_ = nullptr;
    QSplitter *aiWorkspaceSplitter_ = nullptr;
    QList<int> aiWorkspaceSizes_;
    AgentMcpRuntime *mcpRuntime_ = nullptr;
    QHash<QString, quesail::AiProfileSecrets> aiSessionSecrets_;
    std::unique_ptr<ApplicationSettingsEditor> settingsEditor_;
    void openAiAssistant();
    void toggleAiAssistant();
    std::unique_ptr<EditorSqlTools> editorSqlTools_;
    ConnectionController *connectionController_;
    QuerySessionController *querySessions_;
    NavigationPane *navigation_;
    QuerySnippetController *snippets_;
    quesail::ui::WorkspaceTabs *tabs_;
    QComboBox *connection_;
    QLabel *status_, *connectionCount_;
    QPointer<SourcePane> sourcePane_;
    QString closingConnectionStatusId_;
    void handleQueryCatalog(const QString &, const quesail::CatalogResult &);
    void handleNavigationCatalog(const QString &, const quesail::CatalogNode &,
                                 const quesail::CatalogResult &);
    struct NamespaceDeletion {
        quesail::ConnectionProfile profile;
        quesail::NamespaceKind kind;
        QString name, request;
        bool started = false;
        bool cascade = false;
        QString expectedIdentity;
        QPointer<NamespaceDropDialog> dialog;
    };
    std::optional<NamespaceDeletion> namespaceDeletion_;
    void dropNamespaceDialog(QTreeWidgetItem *, bool cascade = false);
    void startPendingNamespaceDrop();
    std::optional<quesail::ConnectionProfile>
    databaseToolProfile(const QString &, const quesail::CatalogNode &);
    void editDatabaseProperties(const QString &, const quesail::CatalogNode &);
    void chooseMySqlDebugCopy(SourcePane *);
    void openDatabaseConsole(const QString &, const quesail::CatalogNode &);
    void openMilvusRecordEditor(const QString&,const quesail::CatalogNode&,bool remove,
                                const std::function<void()>& refreshed);
    void openVectorRecordEditor(const QString&,const quesail::CatalogNode&,const QString& operation,
                                const std::function<void()>& refreshed);
    void openDocumentEditor(const QString&,const quesail::CatalogNode&,const QString&);
    void openEtcdKeyEditor(const QString&, const quesail::CatalogNode&, const QString&,
                          const std::function<void()>& refreshed);
    void openNacosEditor(const QString&, const quesail::CatalogNode&, const QString&,
                         const std::function<void()>& refreshed = {});
    void openConsulAclEditor(const QString&, const quesail::CatalogNode&, const QString&);
    void openZooKeeperEditor(const QString&, const quesail::CatalogNode&, const QString&,
                             const std::function<void()>& refreshed);
    void openDynamoActions(const QString &, const quesail::CatalogNode &, const QString &operation);
    void applyDatabaseConsoleSettings();
    bool databaseConsoleHasTransaction(QWidget *) const;
    void openDriverManager(quesail::DatabaseKind selected = quesail::DatabaseKind::Unknown,
                           std::function<void(QString)> resume = {}, int savedSection = -1);
    bool returnFromDriverManager(WorkspacePane*);
    void openDatabaseSearch(const QString &, const quesail::CatalogNode &);
    void openDatabaseSearch(const QString &, const quesail::CatalogNode &, const QJsonObject& restoredState);
    void runDatabaseSqlFile(const QString &, const quesail::CatalogNode &);
    void dumpDatabaseSql(const QString &, const quesail::CatalogNode &,
                         bool withData);
    void showDatabaseDictionary(const QString &, const quesail::CatalogNode &);
    struct QueryCatalogRequest {
        QPointer<QueryPane> pane;
        QString profileId, database;
        bool schema = false;
    };
    QHash<QString, QueryCatalogRequest> queryCatalogRequests_;
    QHash<QString, QStringList> queryDatabases_, querySchemas_;
    bool showNamespaceChoice(quesail::DatabaseKind, const quesail::CatalogNode &) const;
    void configureQueryContext(QueryPane *, bool preserveInput = false);
    void requestQueryCatalog(QueryPane *, bool schema);
    bool changeQueryContext(QueryPane *, QueryContextPart part);
    void cacheQueryCatalog(const QString &, const quesail::CatalogNode &,
                           const quesail::CatalogResult &, const QueryPane *requestingPane = nullptr);
    quesail::ui::QuickEntryBar *quickEntries_;
    QToolButton *removeConnectionButton_;
    QAction *newConnectionAction_ = nullptr, *renameAction_ = nullptr,
            *removeAction_ = nullptr, *editConnectionAction_ = nullptr;
    QAction *connectAction_ = nullptr, *disconnectAction_ = nullptr,
            *refreshAction_ = nullptr;
    QAction *newTableAction_ = nullptr, *alterTableAction_ = nullptr,
            *runAction_ = nullptr, *formatAction_ = nullptr,
            *exportAction_ = nullptr;
    QString dataDirectory_;
    StartupTiming *startupTiming_ = nullptr;
    ApplicationHelp *applicationHelp_ = nullptr;
    QJsonObject tableSettings_;
    bool tableSettingsWritable_ = true;
    bool saveTableSettings(const QJsonObject &);
    void saveTableView(QTreeWidgetItem *);
    void openTableView(QTreeWidgetItem *, const QJsonObject &);
    bool restoredSession_ = false;
    bool autoConnectOnStartup_ = true;
    void restoreSession();
    void setupMenus();
    quesail::CatalogNode quickEntryContext(QString &profileId) const;
    void openQueryLibraryFile(const QString& id, const QString& database, const QString& schema, const QString& file);
    void openQueryLibrary(const QString &id = {}, const QString &database = {},
                          const QString &schema = {}, const QString &group = {});
    void saveQueryInLibrary(QueryPane *);
    void browseServerObjects(bool events);
    void openMysqlEventList(const QString &id, const quesail::CatalogNode &context, bool readNow);
    ServerAccountsPane *openServerAccounts(const QString &id, const QString &database = {}, bool readNow = true);
    MySqlAccountsPane *openMySqlAccounts(const QString &id, bool readNow = true);
    ScheduledJobsPane *openScheduledJobs(const QString &, const quesail::CatalogNode &, bool readNow);
    void openScheduledJobEditor(const QString &, const quesail::CatalogNode &, const quesail::ScheduledJob &,
                                ScheduledJobsPane *, const QJsonObject &state = {});
    void openMysqlEventEditor(const QString &, const quesail::CatalogNode &, const quesail::MysqlEventDefinition &,
                              QueryPane *, const QString &listSql, const QJsonObject &state = {});
    bool restoreEventWorkspace(const QJsonObject &);
    void attachEventEditor(EventEditorPane *, const QString &, WorkspacePane *, std::function<void()>);

    void showQuickBi();
    void showQuickBackup();
    void showQuickAutomation();
    void loadQuickAutomation();
    void runScheduledBackup(bool now = false);
    void startSqliteBackup(const QString &source, const QString &destination,
                           bool scheduled = false);
    void startBackupOperation(std::function<QString(const quesail::TaskContext&)> operation,
                              const QString& title, const QString& destination, bool scheduled,
                              const QString& resource, bool fileOutput = true);
    QString quickBackup_;
    QTimer *quickBackupTimer_ = nullptr;
    QJsonObject quickBackupSchedule_;
    bool saveQuickBackupSchedule(const QJsonObject &);
    void editFocused(int operation);
    void updateNodeActions();
    void updateWorkspaceActions();
    SqlEditor *snippetActionEditor() const;
    void updateServerInfo(const QString &, const QString &,
                          quesail::DatabaseVersion);
    void closeDatabase(QTreeWidgetItem *);
    void populateNavigationMenu(QMenu *, QTreeWidgetItem *);
    void appendKylinActions(QMenu&,const QString&,const quesail::CatalogNode&,bool,
                            const std::function<void()>& refreshSearch);
    void startKylinInternalBulk(const QString&,const quesail::CatalogNode&,bool drop);
    void populateCatalogMenu(QMenu *, QTreeWidgetItem *, const std::function<void()> &refreshSearch);
    ObjectsPane *createObjectsPane(const quesail::ConnectionProfile &,
                                   const quesail::CatalogNode &);
    void openObjects(QTreeWidgetItem *, bool activate = true);
    void refreshObjectBrowser(ObjectsPane*, bool load);
    void changeObjectBrowserContext(ObjectsPane*, const QString &id, const quesail::CatalogNode &scope);
    void refreshObjectsPanes();
    void generateStatement(QTreeWidgetItem *, quesail::StatementTemplate);
    void openSqlFile();
    void saveCurrentDocument(bool saveAs = false);
    ErPane *createErPane();
    void newErProject();
    void openErProject();
    void importErProject(QTreeWidgetItem *context = nullptr);
    void importErProject(const QString &profileId, const quesail::CatalogNode &);
    bool saveWorkspace();
    void openObject(QTreeWidgetItem *, bool definition);
    void
    newQuery(const QString &sql = {}, const QString &profileId = {},
             const QString &database = {},
             quesail::WorkspaceTabKind kind = quesail::WorkspaceTabKind::Query,
             const QString &schema = {}, bool forceSqlEditor = false,
             bool useSelectedConnection = true);
    void openTableDesigner(QTreeWidgetItem *, bool existing);
    void openTableDesigner(const QString &id, quesail::CatalogNode, bool existing);
    TablePane *createTablePane(const quesail::ConnectionProfile &,
                               const quesail::CatalogNode &, bool existing);
    void editTableChild(QTreeWidgetItem *, int operation = 0);
    bool hasTableDataDraft(const QString &, const quesail::CatalogNode &) const;
    void handleTableStructureSaved(const QString &, const quesail::CatalogNode &);
    DataPane *createDataPane(const quesail::ConnectionProfile &,
                             const quesail::CatalogNode &);
    SourcePane *createSourcePane(const quesail::ConnectionProfile &,
                                 const quesail::CatalogNode &, bool existing, bool asTab = true);
    void addSourceTab(SourcePane *);
    void focusSourceEditor(SourcePane *);
    SourcePane *findSourceEditor(const QString &, const quesail::CatalogNode &, bool includeDraft = false) const;
    PackageSplitPane *addPackageSplitTab(SourcePane *, SourcePane *, bool restored = false);
    void openPackageSplit(const QString &, const quesail::CatalogNode &);
    void restoreSourceTab(const quesail::ConnectionProfile &, const QJsonObject &);
    void withPackageBody(const QString &, const quesail::CatalogNode &,
                         std::function<void(quesail::CatalogNode, bool)>);
    void sequenceDialog(const QString &, quesail::CatalogNode, bool existing);
    void openSource(QTreeWidgetItem *, bool existing);
    void openSource(const QString &profileId, quesail::CatalogNode, bool existing);
    void openPackageBody(const QString&, const quesail::CatalogNode&);
    void recoverPackageBodyDrafts(SourcePane*,const QVector<quesail::SourceDefinition>&);
    void loadSource(SourcePane *);
    void saveSource(SourcePane *);
    void populateBatchObjectMenu(QMenu *, const QString &, const QVector<quesail::CatalogNode> &);
    void submitBatchObjectSql(const QString &, const QVector<quesail::CatalogNode> &,
                              std::optional<quesail::StatementTemplate>, bool saveFile);
    void submitCatalogDdl(const QString &, const quesail::CatalogNode &, quesail::CatalogDdl);
    void deleteSelectedObjects(const QString &, const QVector<quesail::CatalogNode> &, bool cascade);
    void materializedViewSettingsDialog(const QString&, const quesail::CatalogNode&);
    void showObjectProperties(const QString &profileId, const quesail::CatalogNode &);
    void changeObject(const QString &profileId, const quesail::CatalogNode &, quesail::CatalogObjectChange);
    void openTriggerFunction(const QString&,const quesail::CatalogNode&);
    void dropSource(QTreeWidgetItem *);
    void callSource(SourcePane *, bool trace = false);
    void showError(const QString &, const QString &);
    bool promptPassword(quesail::ConnectionProfile &);
    void syncConnections();
    void closeConnection(QTreeWidgetItem *);
    void openSshWorkspace(const QString &id);
    RedisBrowserPane *openRedisBrowser(const QString &id, const QString &database = {}, bool scan = true);
    void openRedisKey(const QString&, const quesail::CatalogNode&);
    RedisConsolePane *openRedisConsole(const QString &id, const QString &database, const QString &draft = {});
    SshPane *createSshPane(const QString &id, bool split, bool connectNow = true);
    QList<SshPane*> sshPanes() const;
    QString chooseSshConnection(const QString &current = {});
    void refreshConnectionStates();
    bool hasConnectionDrafts(const QString &) const;
    void addConnection();
    void editConnection();
    void handleConnectionSaved(const QString &id, bool edited, bool endpointChanged);
    void namespaceDialog(QTreeWidgetItem *, quesail::NamespaceKind);
    void cqlTableDialog(const QString&, const quesail::CatalogNode&, quesail::CqlTableAction);
    void cqlViewDialog(const QString&, const quesail::CatalogNode&, bool edit);
    void cqlIndexDialog(const QString&, const quesail::CatalogNode&, bool drop);
    void innoDbTablespaceTransportDialog(const QString &id, const quesail::CatalogNode &);
    void tablespaceDialog(const QString &id, const quesail::CatalogNode &, quesail::TablespaceAction);
    void db2TableMoveDialog(const QString &id, const quesail::CatalogNode &);
    void db2MqtDialog(const QString &id, const quesail::CatalogNode &, quesail::Db2MqtAction);
    void sqlServerIndexedViewDialog(const QString &id, const quesail::CatalogNode &, bool existing);
    bool bulkTableBusy_ = false;
    void bulkTableDialog(const QString &, const quesail::CatalogNode &, bool drop);
    void tableTaskDialog(QTreeWidgetItem *, quesail::TableAction,
                         const QString &option = {}, bool withData = true, bool cascade = false);
    void tableTaskDialog(const QString &id, quesail::CatalogNode, quesail::TableAction,
                         const QString &option = {}, bool withData = true, bool cascade = false);
    void pasteTable(QTreeWidgetItem *);
    int addWorkspaceTab(WorkspacePane *, const QString &, const QIcon &icon = {});
    QVector<QPointer<WorkspacePane>> pendingCloseTabs_;
    QString pendingCloseEdit_, pendingEditAfterClose_;
    bool workspaceCloseFlow_ = false;
    void requestCloseWorkspaceTab(WorkspacePane *);
    bool prepareWorkspaceClose(WorkspacePane *, bool transactionConfirmed);
    void closeWorkspacePanes(const QVector<QPointer<WorkspacePane>> &,
                             const QString &editAfter = {},
                             bool transactionConfirmed = false);
    void finishPendingWorkspaceClose();
    void resumeConnectionEdit();
    bool confirmConnectionTabClosure(const QString &);
    void disposeWorkspacePane(WorkspacePane *);
    void removeConnection();
    void eraseConnection(const QString &id);
    void formatCurrent();
    void formatWorkspaceEditor(SourcePane *);
    void showSettings(int category = 0, const QString &mcpConnection = {}, const QString &mcpDatabase = {});
    void applyEditorSettings();
    void exportCurrent();
    QueryPane *currentPane() const;
    void refreshWorkspaceActivity();
    void closeEvent(QCloseEvent *) override;
    void paintEvent(QPaintEvent *) override;
};
