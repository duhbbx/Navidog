#include "components.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "objects_pane.hpp"
#include "query_pane.hpp"
#include <QLabel>
#include <QPointer>
#include <QSignalBlocker>
#include <QTabWidget>
#include <algorithm>
ObjectsPane *
MainWindow::createObjectsPane(const navidog::ConnectionProfile &profile,
                              const navidog::CatalogNode &folder) {
  auto *pane = new ObjectsPane;
  pane->setContext(profile, folder);
  connect(pane, &ObjectsPane::connectionRequested, this, [this, pane](const QString &id) {
    if (!id.isEmpty() && id != pane->profileId)
      changeObjectBrowserContext(pane, id, {});
  });
  connect(pane, &ObjectsPane::scopeRequested, this, [this, pane](const navidog::CatalogNode &scope) {
    changeObjectBrowserContext(pane, pane->profileId, scope);
  });
  const int index = addWorkspaceTab(pane, "对象", navidog::ui::objectIcon(folder.kind, true));
  tabs_->setTabToolTip(index, profile.name + " · " + folder.name);
  connect(pane, &ObjectsPane::contextRequested, this,
          [this, pane](const navidog::CatalogNode &node, const QPoint &global) {
            if (auto *item = navigation_->catalogItem(pane->profileId, node))
              navigation_->showContextMenu(item, global);
          });
  connect(&service_, &navidog::QueryService::objectDetailsCompleted,
          pane, &ObjectsPane::showDetails);
  connect(pane, &ObjectsPane::detailsRequested, this,
          [this, pane](const navidog::CatalogNode &node, const QString &request) {
            const QPointer<ObjectsPane> guarded(pane);
            navidog::CatalogObjectDetails unavailable;
            if (service_.busy()) {
              unavailable.error = "请等待当前数据库操作完成，再刷新定义。";
            } else {
              const auto target = databaseToolProfile(pane->profileId, node);
              if (!guarded) return;
              if (!target)
                unavailable.cancelled = true;
              else if (service_.objectDetails(*target, node, request)) {
                refreshWorkspaceActivity();
                return;
              } else {
                unavailable.error = "请等待当前数据库操作完成，再刷新定义。";
              }
            }
            guarded->showDetails(request, unavailable);
          });
  connect(pane, &ObjectsPane::actionRequested, this,
          [this, pane](const QString &action, const navidog::CatalogNode &node) {
            if (service_.busy()) {
              status_->setText("请等待当前操作完成");
              return;
            }
            auto *item = navigation_->catalogItem(pane->profileId, node);
            if (!item) {
              if (action == "refresh") refreshObjectBrowser(pane, true);
              return;
            }
            navigation_->selectItem(item);
            const bool table = node.kind == "table";
            if (action == "refresh") {
              navigation_->expandCatalog(item, true);
              item->setExpanded(true);
            } else if (action == "create" && node.kind == "sequences") {
              sequenceDialog(pane->profileId,node,false);
            } else if (action == "design" && node.kind == "sequence") {
              sequenceDialog(pane->profileId,node,true);
            } else if (action == "create") {
              if (node.kind == "tables" || node.kind == "tableGroup")
                openTableDesigner(item, false);
              else
                openSource(item, false);
            } else if (action == "design") {
              if (pane->definitionOnly())
                openObject(item, true);
              else if (table)
                openTableDesigner(item, true);
              else
                openSource(item, true);
            } else if (action == "open") {
              if (table || navidog::isSourceRelation(node.kind) || node.kind == "redisKey" || node.kind == "mongoCollection")
                openObject(item, false);
              else if (node.kind == "tableGroup")
                openObjects(item);
              else
                openObject(item, true);
            } else if (action == "delete") {
              if (table)
                tableTaskDialog(item, navidog::TableAction::Drop);
              else
                dropSource(item);
            }
          });
  refreshObjectBrowser(pane, false);
  return pane;
}
void MainWindow::openObjects(QTreeWidgetItem *item, bool activate) {
  if (!item)
    return;
  auto node = item->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>();
  if (node.kind == "redisKeys" || node.kind == "redisDatabase" || node.kind == "redisQuery") {
    if (activate) {
      const auto id = item->data(0, Qt::UserRole).toString();
      if (node.kind == "redisQuery") newQuery({}, id, node.database);
      else openRedisBrowser(id, node.database);
    }
    return;
  }
  if (!QStringList{"tables", "tableGroup", "views", "materializedViews", "functions", "procedures", "triggers", "sequences", "packages"}
           .contains(node.kind))
    return;
  const auto id = item->data(0, Qt::UserRole).toString();
  auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == id; });
  if (profile == profiles_.end())
    return;
  ObjectsPane *pane = nullptr;
  for (int i = 0; i < tabs_->count(); ++i)
    if ((pane = dynamic_cast<ObjectsPane *>(tabs_->widget(i))))
      break;
  if (!pane)
    pane = createObjectsPane(*profile, node);
  else
    pane->setContext(*profile, node);
  if (activate)
    tabs_->setCurrentWidget(pane);
  refreshObjectBrowser(pane, activate);
}

void MainWindow::changeObjectBrowserContext(ObjectsPane *pane, const QString &id,
                                            const navidog::CatalogNode &scope) {
  const auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](const auto &entry) { return entry.id == id; });
  if (profile == profiles_.end()) {
    refreshObjectBrowser(pane, false);
    return;
  }
  auto folder = pane->folder;
  if (folder.kind == "tableGroup") {
    folder.kind = "tables";
    folder.name = "表";
  }
  folder.database = navidog::usesSchemaAtConnection(profile->driver) ? QString{} : scope.database;
  folder.schema = scope.schema;
  folder.object.clear();
  folder.key.clear();
  pane->setContext(*profile, folder);
  refreshObjectBrowser(pane, true);
}

void MainWindow::refreshObjectBrowser(ObjectsPane *pane, bool load) {
  const auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](const auto &entry) { return entry.id == pane->profileId; });
  const auto scopes = navigation_->namespaces(pane->profileId);
  auto *item = navigation_->catalogItem(pane->profileId, pane->folder);
  if (!item && (load || pane->waitingForFolder) && profile != profiles_.end() &&
      pane->folder.database.isEmpty() && pane->folder.schema.isEmpty() && !scopes.isEmpty()) {
    const auto preferred = std::find_if(scopes.begin(), scopes.end(), [&](const auto &scope) {
      if (navidog::usesSchemaAtConnection(profile->driver))
        return !profile->user.isEmpty() && scope.schema == profile->user;
      return !profile->database.isEmpty() && scope.database == profile->database && scope.schema.isEmpty();
    });
    if (preferred != scopes.end() || scopes.size() == 1) {
      changeObjectBrowserContext(pane, pane->profileId, preferred != scopes.end() ? *preferred : scopes.front());
      return;
    }
  }
  QVector<navidog::CatalogNode> nodes;
  bool truncated = false;
  bool loaded = false;
  if (item && profile != profiles_.end()) {
    const auto node = item->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>();
    pane->setContext(*profile, node);
    for (int i = 0; i < item->childCount(); ++i) {
      auto *child = item->child(i);
      if (child->data(0, Qt::UserRole + 2).isValid())
        nodes << child->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>();
      else if (!NavigationPane::isConnectionGroup(child))
        truncated = true;
    }
    loaded = item->data(0, Qt::UserRole + 3).toBool() || node.kind == "tableGroup";
  }
  QVector<navidog::ConnectionProfile> entries;
  for (const auto &entry : profiles_)
    if (entry.id == pane->profileId ||
        (entry.driver != navidog::DatabaseKind::Ssh && !navidog::isCommandDatabase(entry.driver)))
      entries << entry;
  pane->setNodes(nodes, loaded, truncated);
  const bool showCurrent = profile == profiles_.end() || showNamespaceChoice(
      profile->driver, {pane->folder.schema.isEmpty() ? "database" : "schema", {},
                        pane->folder.database, pane->folder.schema});
  pane->setContextChoices(entries, scopes, item != nullptr, showCurrent);
  pane->setBusy(service_.busy());
  if (profile != profiles_.end()) {
    QStringList tooltip{profile->name, pane->folder.database, pane->folder.schema, pane->folder.name};
    tooltip.removeAll(QString{});
    tabs_->setTabToolTip(tabs_->indexOf(pane), tooltip.join(" · ").toHtmlEscaped());
  }
  if (item && (load || pane->waitingForFolder)) {
    pane->waitingForFolder = false;
    if (load) navigation_->selectItem(item);
    item->setExpanded(true);
    navigation_->requestLoad(item);
    return;
  }
  if (!load) return;
  pane->waitingForFolder = true;
  for (const auto &scope : scopes) {
    if (scope.database == pane->folder.database && scope.schema == pane->folder.schema) {
      if (auto *parent = navigation_->catalogItem(pane->profileId, scope)) {
        navigation_->selectItem(parent);
        navigation_->openDatabase(parent);
        return;
      }
    }
  }
  if (auto *root = navigation_->connectionItem(pane->profileId)) {
    navigation_->selectItem(root);
    navigation_->openConnection(root);
  }
}

void MainWindow::refreshObjectsPanes() {
  for (int i = 0; i < tabs_->count(); ++i)
    if (auto *pane = dynamic_cast<ObjectsPane *>(tabs_->widget(i)))
      refreshObjectBrowser(pane, false);
}

void MainWindow::handleNavigationCatalog(const QString &profileId,
                                         const navidog::CatalogNode &loadedNode,
                                         const navidog::CatalogResult &result) {
  cacheQueryCatalog(profileId, loadedNode, result);
  const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &entry) { return entry.id == profileId; });
  if (loadedNode.kind == "connection" && profile != profiles_.cend() &&
      result.error.isEmpty() && !result.cancelled) {
    for (int i = 0; i < tabs_->count(); ++i)
      if (auto *p = dynamic_cast<QueryPane *>(tabs_->widget(i));
          p && p->profileId == profileId &&
          p->databaseContext->property("databaseSelectable").toBool()) {
        QSignalBlocker blocker(p->databaseContext);
        auto current = p->databaseContext->currentText();
        for (const auto &node : result.nodes)
          if (node.kind == "database" && showNamespaceChoice(profile->driver, node) &&
              p->databaseContext->findText(node.database) < 0)
            p->databaseContext->addItem(node.database);
        p->databaseContext->setCurrentText(current);
      }
  }
  refreshObjectsPanes();
}
