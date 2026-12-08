#pragma once

#include "application_settings.hpp"
#include "quesail/catalog.hpp"
#include "quesail/query_snippets.hpp"
#include <QJsonObject>
#include <QList>
#include <QPersistentModelIndex>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>
#include <utility>

class QMenu;
class QLabel;
class QTreeWidgetItem;
namespace quesail {
struct ConnectionGroup;
struct ConnectionProfile;
class ProfileStore;
class QueryService;
enum class NodeAction;
namespace ui {
class ObjectTree;
class TextInput;
class Button;
} // namespace ui
} // namespace quesail

class NavigationPane final : public QWidget {
    Q_OBJECT

  public:
    using CredentialPrompt = std::function<bool(quesail::ConnectionProfile &)>;
    using NodePredicate = std::function<bool(const quesail::CatalogNode &)>;
    using SaveTableSettings = std::function<bool(const QJsonObject &)>;

    NavigationPane(quesail::QueryService &service,
                   QVector<quesail::ConnectionProfile> &profiles,
                   const quesail::ProfileStore &profileStore,
                   QString metadataPath,
                   QJsonObject &tableSettings,
                   SaveTableSettings saveTableSettings, CredentialPrompt prompt,
                   QWidget *parent = nullptr);

    void setObjectNavigationSettings(const ObjectNavigationSettings &);
    QTreeWidgetItem *currentItem() const;
    QTreeWidgetItem *connectionItem(const QString &id) const;
    QTreeWidgetItem *catalogItem(const QString &id,
                                 const quesail::CatalogNode &node) const;
    QTreeWidgetItem *findCatalogItem(const QString &id,
                                     const NodePredicate &matches) const;
    QVector<quesail::CatalogNode> namespaces(const QString &id) const;
    void selectItem(QTreeWidgetItem *, bool reveal = false);
    void focusTree();
    QPersistentModelIndex indexFor(QTreeWidgetItem *) const;
    QTreeWidgetItem *itemFor(const QPersistentModelIndex &) const;

    const QVector<quesail::ConnectionGroup> &connectionGroups() const;
    void setConnectionGroups(QVector<quesail::ConnectionGroup> groups);
    static bool isConnectionGroup(const QTreeWidgetItem *);
    QString selectedConnectionGroup() const;
    QString selectedObjectCategory() const;
    void addConnectionGroup();
    void renameSelection();
    void appendGroupAction(QMenu &, quesail::NodeAction, QTreeWidgetItem *);
    static QString tableSettingsKey(const QString &,
                                    const quesail::CatalogNode &);
    void updateTableSettingsForObjectChange(const QString &id,
                                            const quesail::CatalogNode &,
                                            const QString &newName = {});
    void removeTableSettings(const QString &, const QVector<quesail::CatalogNode> &);
    void rebuild();
    void setSnippetLibrary(quesail::QuerySnippetLibrary);
    void refreshQueryLibraryTree();
    int refreshConnectionStates(const QString &disconnectingProfile);
    void updateConnectionTooltip(const quesail::ConnectionProfile &profile);
    void clearConnectionCatalog(QTreeWidgetItem *);
    bool namespaceOpen(QTreeWidgetItem *) const;
    void clearNamespace(QTreeWidgetItem *);

    void openConnection(QTreeWidgetItem *);
    void setSshConnected(const QString &id, bool connected);
    bool connectionOpen(const QString &id) const;
    void openDatabase(QTreeWidgetItem *);
    void requestLoad(QTreeWidgetItem *);
    void expandCatalog(QTreeWidgetItem *, bool refresh = false,
                       bool isolated = false);
    void queueRefresh(const QString &profileId);
    void scheduleRefresh();
    void invalidateTable(const QString &id, const quesail::CatalogNode &table);
    void refreshFolder(const QString &id, const quesail::CatalogNode &context,
                       const QString &kind, bool onlyExpanded = false);

    void navigateFolder(const QString &kind);
    void cancelFolderNavigation();
    void showContextMenu(QTreeWidgetItem *, const QPoint &global);
    bool dialogOpen() const { return dialogOpen_; }
    void setDialogOpen(bool open);

  signals:
    void selectionChanged();
    void sshRequested(const QString &id);
    void snippetRequested(const QString &id);
    void queryLibraryRefreshRequested();
    void queryLibraryFileRequested(const QString& profile, const QString& database,
                                   const QString& schema, const QString& file);
    void queryLibraryRequested(const QString &profile, const QString &database,
                               const QString &schema, const QString &group);
    void treeRebuilt();
    void connectionRenamed(const QString &id, const QString &name);
    void objectsRequested(QTreeWidgetItem *item);
    void serverAccountsRequested(const QString& profileId);
    void previewRequested(QTreeWidgetItem *item);
    void tableChildRequested(QTreeWidgetItem *item);
    void sourceRequested(QTreeWidgetItem *item);
    void populateContextMenu(QMenu *menu, QTreeWidgetItem *item);
    void populateBatchContextMenu(QMenu *menu, const QString &profileId, const QVector<quesail::CatalogNode>&);
    void catalogActivityChanged();
    void serverInfoReceived(const QString &id, const QString &version,
                            quesail::DatabaseVersion detected);
    void catalogLoaded(const QString &id, const quesail::CatalogNode &node,
                       const quesail::CatalogResult &result);
    void statusChanged(const QString &message);
    void errorOccurred(const QString &title, const QString &detail);

  private:
    quesail::QueryService &service_;
    QVector<quesail::ConnectionProfile> &profiles_;
    const quesail::ProfileStore &profileStore_;
    QVector<quesail::ConnectionGroup> groups_;
    CredentialPrompt prompt_;
    quesail::ui::ObjectTree *tree_;
    quesail::ui::TextInput *search_;
    quesail::ui::Button *locate_;
    const QString metadataPath_;
    QWidget *cachedResults_;
    QLabel *cachedResultsTitle_;
    quesail::ui::ObjectTree *cachedTree_;
    QTimer cachedSearchDelay_;
    quint64 cachedSearchRevision_ = 0;
    bool cachedSearchRunning_ = false;
    ObjectNavigationSettings objectNavigation_;
    QJsonObject &tableSettings_;
    SaveTableSettings saveTableSettings_;
    QSet<QString> openedDatabases_, openedSsh_;
    QString catalogRequest_, refreshRequest_;
    QList<QPersistentModelIndex> pendingLoads_, refreshItems_, countParents_;
    struct CountPrefetch {
        QPersistentModelIndex parent;
        QVector<QPersistentModelIndex> folders;
        QString request;
        quesail::Cancellation stop;
    };
    std::optional<CountPrefetch> countPrefetch_;
    struct FolderNavigation {
        QPersistentModelIndex parent;
        QString kind;
    };
    std::optional<FolderNavigation> pendingFolder_;
    struct CachedLocation {
        QString profileId;
        QVector<quesail::CatalogNode> path;
        QPersistentModelIndex waiting;
        QSet<QPersistentModelIndex> checked;
    };
    std::optional<CachedLocation> cachedLocation_;
    bool refreshScheduled_ = false;
    bool menuOpen_ = false;
    bool dialogOpen_ = false;
    QList<std::pair<QString, quesail::CatalogResult>> deferredResults_;

    quesail::QuerySnippetLibrary snippets_;
    bool snippetRefreshPending_ = false;
    void refreshSnippetNodes();
    void renderSnippetChildren(QTreeWidgetItem *, const QString &groupId = {});
    enum class TableGroupAction { Create, Assign, Remove, Rename, Delete };
    void renameConnection(const QString &id);
    void renameConnectionGroup(const QString &id);
    void deleteConnectionGroup(const QString &id);
    void moveConnection(const QString &id, const QString &groupId);
    void reorderNavigation(QTreeWidgetItem *source, QTreeWidgetItem *parent,
                           const QTreeWidgetItem *anchor, bool after);
    void reparentConnection(QTreeWidgetItem *source, QTreeWidgetItem *oldParent,
                            QTreeWidgetItem *parent);
    bool saveConnectionLayout(QVector<quesail::ConnectionProfile> profiles,
                              QVector<quesail::ConnectionGroup> groups);
    bool persistConnectionLayout(QVector<quesail::ConnectionProfile> profiles,
                                 QVector<quesail::ConnectionGroup> groups);
    QString askName(const QString &title, const QString &label,
                    const QString &current = {});
    void manageTableGroup(const QString &id, const quesail::CatalogNode &,
                          TableGroupAction, QString name = {});
    void regroupTables(const QString &id, const quesail::CatalogNode &);
    void activate(QTreeWidgetItem *);
    void updateTreePresentation();
    void updateLocateAvailability();
    void locateCachedItem(QTreeWidgetItem *);
    void advanceCachedLocation();
    void scheduleCachedSearch();
    void searchCachedObjects();
    void refreshNextItem();
    void queueCatalogRefresh(const QString &profileId, bool includeSqliteRoot);
    bool prefetchCountsEnabled() const;
    void queueCountPrefetch(QTreeWidgetItem *);
    void prefetchNextCounts();
    void applyPrefetchedCounts(const QString &, const QVector<quesail::CatalogChildCount> &);
    void invalidatePrefetchedCounts(const QString &profileId = {});
    void applyCatalogResult(const QString &request, const quesail::CatalogResult &);
    bool openNavigationFolder(QTreeWidgetItem *parent, const QString &kind);
    QTreeWidgetItem *addCatalogItem(QTreeWidgetItem *, const QString &,
                                    const quesail::CatalogNode &);
    void reconcileCatalogChildren(QTreeWidgetItem *,
                                  const QVector<quesail::CatalogNode> &,
                                  bool truncated);
    void renderTableFolder(QTreeWidgetItem *,
                           const QVector<quesail::CatalogNode> &,
                           bool truncated = false);
    QString databaseKey(QTreeWidgetItem *) const;
};
