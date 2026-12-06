#pragma once
#include "workspace_pane.hpp"
#include "navidog/object_management.hpp"
#include <QPoint>
#include <QTimer>
namespace navidog::ui {
class ObjectGrid;
class ContextSelect;
}
class QStandardItemModel;
class QSortFilterProxyModel;
class QLabel;
class QToolButton;
class QFormLayout;
class QTabWidget;
class SqlReadOnlyView;
class ObjectsPane final : public WorkspacePane {
  Q_OBJECT
  QStandardItemModel *model_;
  QSortFilterProxyModel *proxy_;
  navidog::ui::ObjectGrid *list_;
  QLabel *count_, *inspectorIcon_, *inspectorName_, *inspectorScope_, *definitionStatus_;
  QFormLayout *properties_;
  QTabWidget *inspector_;
  SqlReadOnlyView *definition_;
  QToolButton *reloadDefinition_;
  navidog::ui::ContextSelect *connection_, *scope_;
  QToolButton *create_, *open_, *design_, *remove_, *refresh_;
  QString connectionName_;
  navidog::DatabaseKind driver_ = navidog::DatabaseKind::Unknown;
  navidog::CatalogNode inspectedNode_;
  navidog::CatalogObjectDetails inspectedDetails_;
  QString detailsRequest_;
  QTimer detailsTimer_;
  bool showTableStatistics_ = false, detailsLoaded_ = false;
  bool definitionOnly_ = false, contextAvailable_ = false;
  bool busy_ = false, writable_ = true, loaded_ = false, truncated_ = false;
  int total_ = 0;
  void updateCount();
  void updateSelection();
  void configureColumns();
  void updateProperties();
  void resetInspection();
  void scheduleDefinition();
  void requestDefinition();

protected:
  void showEvent(QShowEvent *) override;

public:
  navidog::CatalogNode folder;
  bool waitingForFolder = false;
  explicit ObjectsPane(QWidget *parent = nullptr);
  bool definitionOnly() const { return definitionOnly_; }
  void setContext(const navidog::ConnectionProfile &,
                  const navidog::CatalogNode &);
  void setContextChoices(const QVector<navidog::ConnectionProfile>&,
                         const QVector<navidog::CatalogNode>&, bool available, bool showCurrent);
  void setNodes(const QVector<navidog::CatalogNode> &, bool loaded,
                bool truncated = false);
  void setBusy(bool) override;
  void showDetails(const QString &request, const navidog::CatalogObjectDetails &);
  navidog::CatalogNode selectedNode() const;
  QJsonObject sessionState() const override;
signals:
  void connectionRequested(const QString &id);
  void scopeRequested(const navidog::CatalogNode &);
  void actionRequested(const QString &, const navidog::CatalogNode &);
  void contextRequested(const navidog::CatalogNode &, const QPoint &);
  void detailsRequested(const navidog::CatalogNode &, const QString &request);
};
