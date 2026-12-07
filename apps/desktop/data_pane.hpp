#pragma once
#include "navidog/cql_table_design.hpp"
#include "export_paths.hpp"
#include "workspace_pane.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/table_actions.hpp"
#include <QAbstractTableModel>
#include <functional>
#include <optional>

namespace navidog { class QueryService; }
namespace navidog::ui { class ObjectGrid; }

class QAction;
class QComboBox;
class QLineEdit;
class QToolButton;
class QTimer;
class QLabel;
// Returns true if submitted data changed or the commit outcome needs a fresh query.
bool editCachedQueryRows(QWidget*, navidog::QueryService&, const navidog::ConnectionProfile&,
                         const navidog::TableDefinition&, const navidog::QueryResult&,const QVector<QString>& versions={});
class DataGridModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    navidog::TableDefinition schema;
    QVector<navidog::DataRowChange> rows;
    bool editable=false, canInsertSingleRow=false, canModifyCqlRow=false, canUpdateSingleRow=false;
    using QAbstractTableModel::QAbstractTableModel;
    int rowCount(const QModelIndex& p={})const override{return p.isValid()?0:rows.size();}
    int columnCount(const QModelIndex& p={})const override{return p.isValid()?0:schema.columns.size();}
    QVariant data(const QModelIndex&,int role)const override;
    QVariant headerData(int,Qt::Orientation,int role)const override;
    Qt::ItemFlags flags(const QModelIndex&)const override;
    bool setData(const QModelIndex&,const QVariant&,int role=Qt::EditRole)override;
    void setPage(const navidog::DataPageResult&);
    void addRow();
    bool canDeleteStagedRows(const QVector<int>&) const;
    void deleteRows(QVector<int>);
    void restoreCell(const QModelIndex&);
    void useDefault(const QModelIndex&);
    bool canUseDefault(const QModelIndex&) const;
    void discard();
    int pendingCount()const;
    QVector<navidog::DataRowChange> changes()const;
    navidog::QueryResult exportResult()const;
signals:
    void pendingChanged();
};
class DataPane final : public WorkspacePane {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<navidog::ConnectionProfile>()>;
    DataPane(const navidog::ConnectionProfile &, const navidog::CatalogNode &,
             navidog::QueryService &, ResolveProfile, QWidget *parent = nullptr);
    bool dirty() const { return model->pendingCount() > 0; }
    bool isLoaded() const { return loaded; }
    const navidog::CatalogNode& tableNode() const { return genericTableStructure_ && loaded ? page.schema.node : node; }
    bool isCommitting() const { return operation_ == Operation::Commit; }
    bool matchesTable(const QString &id, const navidog::CatalogNode &table,
                      bool wholeSchema = false) const;
    QString tabTitle() const;
    QJsonObject viewSettings() const;
    navidog::QueryResult cachedRows() const { return model->exportResult(); }
    navidog::ui::ExportContext exportContext() const { return exportContext_; }
    void setBusy(bool) override;
    void updateWorkspaceActivity(Activity activity) override { setBusy(activity.exclusiveOperation); }
    void finishCellEditing();
    void cancelLoad();
    void preventEditingAfterSchemaChange();
    void preventEditingAfterConnectionChange();
    void requestRefresh();
    void stopAutomaticRefresh();
    void openSavedView(const QJsonObject &);
    void invalidateTable(const QString &replacementName = {});
    void exportData();
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

signals:
    void activityChanged();
    void operationFinished();
    void statusChanged(const QString &message);
    void errorOccurred(const QString &title, const QString &detail);
    void tabTitleChanged(const QString &title);
    void tableDesignRequested();
    void cqlTableEditRequested(const navidog::CatalogNode&, navidog::CqlTableAction);
    void tablePropertiesRequested();
    void tableTaskRequested(navidog::TableAction);

private:
    enum class Operation { Idle, Load, Commit };
    navidog::QueryService &service_;
    ResolveProfile resolveProfile_;
    navidog::ui::ExportContext exportContext_;
    navidog::DatabaseKind driver_;
    navidog::CatalogNode node;
    navidog::DataPageResult page;
    navidog::DataPageRequest pending;
    QString requestId_;
    Operation operation_ = Operation::Idle;
    bool busy_ = false, loaded = false, blocked = false;
    bool automaticRead_ = false;
    QTimer *autoRefresh_;
    QAction *autoRefreshOff_;
    QToolButton *autoRefreshButton_, *columns_, *columnJump_, *advancedCriteria_;
    QVector<QToolButton*> objectButtons_;
    QToolButton* genericTableStructure_ = nullptr;
    QToolButton* cqlTableStructure_ = nullptr;
    QVector<QAction*> writeTools_;
    std::optional<navidog::ConnectionProfile> autoRefreshProfile_;

    DataGridModel *model;
    navidog::ui::ObjectGrid *grid;
    QToolButton *refresh, *add, *remove, *commit, *discard, *stop, *first,
        *previous, *next, *apply;
    QComboBox *filterColumn, *filterOp, *sortColumn, *direction, *pageSize;
    QLineEdit *filterValue;
    QLabel *summary, *transaction;

    std::optional<navidog::ConnectionProfile> targetProfile();
    bool loadPage(bool automatic = false);
    void setAutoRefreshInterval(int seconds);
    void refreshAutomatically();
    QVector<int> selectedRowsForDeletion() const;
    void commitChanges();
    void finishPage(const QString &, const navidog::DataPageResult &);
    void finishCommit(const QString &, const navidog::DataCommitResult &);
    void startOperation(Operation, const QString &id, const QString &message);
    void finishOperation();
    QString applyPageResult(const navidog::DataPageResult &);
    QString applyCommitResult(const navidog::DataCommitResult &);
    void updateActions();
    void showCell();
    void editDataCriteria();
    void showColumnSortMenu(const QPoint&);
    void updateSortIndicator();
    void acceptPage(const navidog::DataPageResult&);
    void prepareFirstPage();
    QVector<navidog::DataPageRequest> history_,pendingHistory_;
    bool confirmDiscard();
    navidog::DataPageRequest controlsRequest()const;
    void queue(const navidog::DataPageRequest&,QVector<navidog::DataPageRequest>);
};
