#pragma once
#include "application_settings.hpp"
#include "workspace_tabs.hpp"
#include "navidog/profile_store.hpp"
#include "navidog/query_service.hpp"
#include "navidog/statement_templates.hpp"
#include <QJsonObject>
#include <QMainWindow>
#include <QIcon>
#include <QPointer>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace navidog::ui { class TaskCenter; }
namespace navidog {
enum class Db2MqtAction;
enum class CqlTableAction;
}
class ApplicationHelp;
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
namespace navidog::ui {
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
    void analyzeCurrent();
    void scheduleUpdateCheck();
    bool restoredSession() const { return restoredSession_; }
  signals:
    void queryFinished();

  private:
    ApplicationSettings preferences_;
    navidog::ProfileStore store_;
    QVector<navidog::ConnectionProfile> profiles_;
    navidog::QueryService service_;
    navidog::BackgroundTasks* tasks_;
    navidog::ui::TaskCenter* taskCenter_;
    std::unique_ptr<MetadataController> metadata_;
    std::unique_ptr<EditorSqlTools> editorSqlTools_;
    ConnectionController *connectionController_;
    QuerySessionController *querySessions_;
    NavigationPane *navigation_;
    QuerySnippetController *snippets_;
    navidog::ui::WorkspaceTabs *tabs_;
    QComboBox *connection_;
    QLabel *status_, *connectionCount_;
    QPointer<SourcePane> sourcePane_;
    QString closingConnectionStatusId_;
    void handleQueryCatalog(const QString &, const navidog::CatalogResult &);
    void handleNavigationCatalog(const QString &, const navidog::CatalogNode &,
                                 const navidog::CatalogResult &);
    struct NamespaceDeletion {
        navidog::ConnectionProfile profile;
        navidog::NamespaceKind kind;
        QString name, request;
        bool started = false;
        bool cascade = false;
        QString expectedIdentity;
        QPointer<NamespaceDropDialog> dialog;
    };
    std::optional<NamespaceDeletion> namespaceDeletion_;
    void dropNamespaceDialog(QTreeWidgetItem *, bool cascade = false);
    void startPendingNamespaceDrop();
    std::optional<navidog::ConnectionProfile>
    databaseToolProfile(const QString &, const navidog::CatalogNode &);
    void editDatabaseProperties(const QString &, const navidog::CatalogNode &);
    void chooseMySqlDebugCopy(SourcePane *);
    void openDatabaseConsole(const QString &, const navidog::CatalogNode &);
    void openMilvusRecordEditor(const QString&,const navidog::CatalogNode&,bool remove,
                                const std::function<void()>& refreshed);
    void openVectorRecordEditor(const QString&,const navidog::CatalogNode&,const QString& operation,
                                const std::function<void()>& refreshed);
    void openDocumentEditor(const QString&,const navidog::CatalogNode&,const QString&);
    void openEtcdKeyEditor(const QString&, const navidog::CatalogNode&, const QString&,
                          const std::function<void()>& refreshed);
    void openNacosEditor(const QString&, const navidog::CatalogNode&, const QString&,
                         const std::function<void()>& refreshed = {});
    void openConsulAclEditor(const QString&, const navidog::CatalogNode&, const QString&);
    void openZooKeeperEditor(const QString&, const navidog::CatalogNode&, const QString&,
                             const std::function<void()>& refreshed);
    void openDynamoActions(const QString &, const navidog::CatalogNode &, const QString &operation);
    void applyDatabaseConsoleSettings();
    bool databaseConsoleHasTransaction(QWidget *) const;
    void openDriverManager(navidog::DatabaseKind selected = navidog::DatabaseKind::Unknown,
                           std::function<void(QString)> resume = {}, int savedSection = -1);
    bool returnFromDriverManager(WorkspacePane*);
    void openDatabaseSearch(const QString &, const navidog::CatalogNode &);
    void openDatabaseSearch(const QString &, const navidog::CatalogNode &, const QJsonObject& restoredState);
    void runDatabaseSqlFile(const QString &, const navidog::CatalogNode &);
    void dumpDatabaseSql(const QString &, const navidog::CatalogNode &,
                         bool withData);
    void showDatabaseDictionary(const QString &, const navidog::CatalogNode &);
    struct QueryCatalogRequest {
        QPointer<QueryPane> pane;
        QString profileId, database;
        bool schema = false;
    };
    QHash<QString, QueryCatalogRequest> queryCatalogRequests_;
    QHash<QString, QStringList> queryDatabases_, querySchemas_;
    bool showNamespaceChoice(navidog::DatabaseKind, const navidog::CatalogNode &) const;
    void configureQueryContext(QueryPane *, bool preserveInput = false);
    void requestQueryCatalog(QueryPane *, bool schema);
    bool changeQueryContext(QueryPane *, QueryContextPart part);
    void cacheQueryCatalog(const QString &, const navidog::CatalogNode &,
                           const navidog::CatalogResult &, const QueryPane *requestingPane = nullptr);
    navidog::ui::QuickEntryBar *quickEntries_;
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
    navidog::CatalogNode quickEntryContext(QString &profileId) const;
    void openQueryLibraryFile(const QString& id, const QString& database, const QString& schema, const QString& file);
    void openQueryLibrary(const QString &id = {}, const QString &database = {},
                          const QString &schema = {}, const QString &group = {});
    void saveQueryInLibrary(QueryPane *);
    void browseServerObjects(bool events);
    void openMysqlEventList(const QString &id, const navidog::CatalogNode &context, bool readNow);
    ServerAccountsPane *openServerAccounts(const QString &id, const QString &database = {}, bool readNow = true);
    MySqlAccountsPane *openMySqlAccounts(const QString &id, bool readNow = true);
    ScheduledJobsPane *openScheduledJobs(const QString &, const navidog::CatalogNode &, bool readNow);
    void openScheduledJobEditor(const QString &, const navidog::CatalogNode &, const navidog::ScheduledJob &,
                                ScheduledJobsPane *, const QJsonObject &state = {});
    void openMysqlEventEditor(const QString &, const navidog::CatalogNode &, const navidog::MysqlEventDefinition &,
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
    void startBackupOperation(std::function<QString(const navidog::TaskContext&)> operation,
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
                          navidog::DatabaseVersion);
    void closeDatabase(QTreeWidgetItem *);
    void populateNavigationMenu(QMenu *, QTreeWidgetItem *);
    void appendKylinActions(QMenu&,const QString&,const navidog::CatalogNode&,bool,
                            const std::function<void()>& refreshSearch);
    void startKylinInternalBulk(const QString&,const navidog::CatalogNode&,bool drop);
    void populateCatalogMenu(QMenu *, QTreeWidgetItem *, const std::function<void()> &refreshSearch);
    ObjectsPane *createObjectsPane(const navidog::ConnectionProfile &,
                                   const navidog::CatalogNode &);
    void openObjects(QTreeWidgetItem *, bool activate = true);
    void refreshObjectBrowser(ObjectsPane*, bool load);
    void changeObjectBrowserContext(ObjectsPane*, const QString &id, const navidog::CatalogNode &scope);
    void refreshObjectsPanes();
    void generateStatement(QTreeWidgetItem *, navidog::StatementTemplate);
    void openSqlFile();
    void saveCurrentDocument(bool saveAs = false);
    ErPane *createErPane();
    void newErProject();
    void openErProject();
    void importErProject(QTreeWidgetItem *context = nullptr);
    void importErProject(const QString &profileId, const navidog::CatalogNode &);
    bool saveWorkspace();
    void openObject(QTreeWidgetItem *, bool definition);
    void
    newQuery(const QString &sql = {}, const QString &profileId = {},
             const QString &database = {},
             navidog::WorkspaceTabKind kind = navidog::WorkspaceTabKind::Query,
             const QString &schema = {}, bool forceSqlEditor = false);
    void openTableDesigner(QTreeWidgetItem *, bool existing);
    void openTableDesigner(const QString &id, navidog::CatalogNode, bool existing);
    TablePane *createTablePane(const navidog::ConnectionProfile &,
                               const navidog::CatalogNode &, bool existing);
    void editTableChild(QTreeWidgetItem *, int operation = 0);
    bool hasTableDataDraft(const QString &, const navidog::CatalogNode &) const;
    void handleTableStructureSaved(const QString &, const navidog::CatalogNode &);
    DataPane *createDataPane(const navidog::ConnectionProfile &,
                             const navidog::CatalogNode &);
    SourcePane *createSourcePane(const navidog::ConnectionProfile &,
                                 const navidog::CatalogNode &, bool existing, bool asTab = true);
    void addSourceTab(SourcePane *);
    void focusSourceEditor(SourcePane *);
    SourcePane *findSourceEditor(const QString &, const navidog::CatalogNode &, bool includeDraft = false) const;
    PackageSplitPane *addPackageSplitTab(SourcePane *, SourcePane *, bool restored = false);
    void openPackageSplit(const QString &, const navidog::CatalogNode &);
    void restoreSourceTab(const navidog::ConnectionProfile &, const QJsonObject &);
    void withPackageBody(const QString &, const navidog::CatalogNode &,
                         std::function<void(navidog::CatalogNode, bool)>);
    void sequenceDialog(const QString &, navidog::CatalogNode, bool existing);
    void openSource(QTreeWidgetItem *, bool existing);
    void openSource(const QString &profileId, navidog::CatalogNode, bool existing);
    void openPackageBody(const QString&, const navidog::CatalogNode&);
    void recoverPackageBodyDrafts(SourcePane*,const QVector<navidog::SourceDefinition>&);
    void loadSource(SourcePane *);
    void saveSource(SourcePane *);
    void populateBatchObjectMenu(QMenu *, const QString &, const QVector<navidog::CatalogNode> &);
    void submitBatchObjectSql(const QString &, const QVector<navidog::CatalogNode> &,
                              std::optional<navidog::StatementTemplate>, bool saveFile);
    void deleteSelectedObjects(const QString &, const QVector<navidog::CatalogNode> &, bool cascade);
    void materializedViewSettingsDialog(const QString&, const navidog::CatalogNode&);
    void showObjectProperties(const QString &profileId, const navidog::CatalogNode &);
    void changeObject(const QString &profileId, const navidog::CatalogNode &, navidog::CatalogObjectChange);
    void openTriggerFunction(const QString&,const navidog::CatalogNode&);
    void dropSource(QTreeWidgetItem *);
    void callSource(SourcePane *, bool trace = false);
    void showError(const QString &, const QString &);
    bool promptPassword(navidog::ConnectionProfile &);
    void syncConnections();
    void closeConnection(QTreeWidgetItem *);
    void openSshWorkspace(const QString &id);
    RedisBrowserPane *openRedisBrowser(const QString &id, const QString &database = {}, bool scan = true);
    void openRedisKey(const QString&, const navidog::CatalogNode&);
    RedisConsolePane *openRedisConsole(const QString &id, const QString &database, const QString &draft = {});
    SshPane *createSshPane(const QString &id, bool split, bool connectNow = true);
    QList<SshPane*> sshPanes() const;
    QString chooseSshConnection(const QString &current = {});
    void refreshConnectionStates();
    bool hasConnectionDrafts(const QString &) const;
    void addConnection();
    void editConnection();
    void handleConnectionSaved(const QString &id, bool edited, bool endpointChanged);
    void namespaceDialog(QTreeWidgetItem *, navidog::NamespaceKind);
    void cqlTableDialog(const QString&, const navidog::CatalogNode&, navidog::CqlTableAction);
    void cqlViewDialog(const QString&, const navidog::CatalogNode&, bool edit);
    void cqlIndexDialog(const QString&, const navidog::CatalogNode&, bool drop);
    void innoDbTablespaceTransportDialog(const QString &id, const navidog::CatalogNode &);
    void tablespaceDialog(const QString &id, const navidog::CatalogNode &, navidog::TablespaceAction);
    void db2TableMoveDialog(const QString &id, const navidog::CatalogNode &);
    void db2MqtDialog(const QString &id, const navidog::CatalogNode &, navidog::Db2MqtAction);
    void sqlServerIndexedViewDialog(const QString &id, const navidog::CatalogNode &, bool existing);
    bool bulkTableBusy_ = false;
    void bulkTableDialog(const QString &, const navidog::CatalogNode &, bool drop);
    void tableTaskDialog(QTreeWidgetItem *, navidog::TableAction,
                         const QString &option = {}, bool withData = true, bool cascade = false);
    void tableTaskDialog(const QString &id, navidog::CatalogNode, navidog::TableAction,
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
    void formatCurrent();
    void formatWorkspaceEditor(SourcePane *);
    void showSettings(int category = 0);
    void applyEditorSettings();
    void exportCurrent();
    QueryPane *currentPane() const;
    void refreshWorkspaceActivity();
    void closeEvent(QCloseEvent *) override;
    void paintEvent(QPaintEvent *) override;
};
