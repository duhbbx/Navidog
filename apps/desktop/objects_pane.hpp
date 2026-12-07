#pragma once
#include "workspace_pane.hpp"
#include "quesail/object_management.hpp"
#include <QPoint>
#include <QTimer>
namespace quesail::ui {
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
  quesail::ui::ObjectGrid *list_;
  QLabel *count_, *inspectorIcon_, *inspectorName_, *inspectorScope_, *definitionStatus_;
  QFormLayout *properties_;
  QTabWidget *inspector_;
  SqlReadOnlyView *definition_;
  QToolButton *reloadDefinition_;
  quesail::ui::ContextSelect *connection_, *scope_;
  QToolButton *create_, *open_, *design_, *remove_, *refresh_;
  QString connectionName_;
  quesail::DatabaseKind driver_ = quesail::DatabaseKind::Unknown;
  quesail::CatalogNode inspectedNode_;
  quesail::CatalogObjectDetails inspectedDetails_;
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
  quesail::CatalogNode folder;
  bool waitingForFolder = false;
  explicit ObjectsPane(QWidget *parent = nullptr);
  bool definitionOnly() const { return definitionOnly_; }
  void setContext(const quesail::ConnectionProfile &,
                  const quesail::CatalogNode &);
  void setContextChoices(const QVector<quesail::ConnectionProfile>&,
                         const QVector<quesail::CatalogNode>&, bool available, bool showCurrent);
  void setNodes(const QVector<quesail::CatalogNode> &, bool loaded,
                bool truncated = false);
  void setBusy(bool) override;
  void showDetails(const QString &request, const quesail::CatalogObjectDetails &);
  quesail::CatalogNode selectedNode() const;
  QJsonObject sessionState() const override;
signals:
  void connectionRequested(const QString &id);
  void scopeRequested(const quesail::CatalogNode &);
  void actionRequested(const QString &, const quesail::CatalogNode &);
  void contextRequested(const quesail::CatalogNode &, const QPoint &);
  void detailsRequested(const quesail::CatalogNode &, const QString &request);
};
