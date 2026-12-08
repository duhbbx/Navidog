#pragma once
#include "quesail/cql_table_design.hpp"
#include "export_paths.hpp"
#include "workspace_pane.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/table_actions.hpp"
#include <QAbstractTableModel>
#include <functional>
#include <optional>

namespace quesail { class QueryService; }
namespace quesail::ui { class ObjectGrid; }

class QAction;
class QComboBox;
class QLineEdit;
class QToolButton;
class QTimer;
class QLabel;
class QMenu;
class ResultModel;
class DataGridModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    quesail::TableDefinition schema;
    QVector<quesail::DataRowChange> rows;
    bool editable=false, canInsertSingleRow=false, canModifyCqlRow=false, canUpdateSingleRow=false;
    using QAbstractTableModel::QAbstractTableModel;
    int rowCount(const QModelIndex& p={})const override{return p.isValid()?0:rows.size();}
    int columnCount(const QModelIndex& p={})const override{return p.isValid()?0:schema.columns.size();}
    QVariant data(const QModelIndex&,int role)const override;
    QVariant headerData(int,Qt::Orientation,int role)const override;
    Qt::ItemFlags flags(const QModelIndex&)const override;
    bool setData(const QModelIndex&,const QVariant&,int role=Qt::EditRole)override;
    void setPage(const quesail::DataPageResult&);
    bool canAddRow() const;
    void addRow();
    bool canDeleteStagedRows(const QVector<int>&) const;
    void deleteRows(QVector<int>);
    void restoreCell(const QModelIndex&);
    void useDefault(const QModelIndex&);
    bool canUseDefault(const QModelIndex&) const;
    void discard();
    int pendingCount()const;
    QVector<quesail::DataRowChange> changes()const;
    quesail::QueryResult exportResult()const;
signals:
    void pendingChanged();
};

class CachedQueryRowsEditor final : public QWidget {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    CachedQueryRowsEditor(quesail::ui::ObjectGrid&, const ResultModel&, quesail::QueryService&,
                          const quesail::ConnectionProfile&, const quesail::EditableQuerySnapshot&, ResolveProfile);
    DataGridModel* model() const { return model_; }
    void attach();
    void appendCellActions(QMenu&, const QModelIndex&);
    void finishCellEditing();
    void invalidate();
    bool dirty() const { return model_->pendingCount() > 0; }
    bool busy() const { return preparing_ || !requestId_.isEmpty(); }
    void updateActions();
signals:
    void closed(const QString& status, bool stale);
    void activityChanged();
private:
    quesail::ui::ObjectGrid& grid_;
    quesail::QueryService& service_;
    quesail::DatabaseKind driver_;
    ResolveProfile resolveProfile_;
    DataGridModel* model_;
    QToolButton *insert_, *remove_, *commit_, *discard_, *close_, *stop_;
    QLabel* status_;
    QString requestId_;
    bool preparing_ = false, stale_ = false;
    QVector<int> selectedRows() const;
    void commit();
    void finish(const QString&, const quesail::DataCommitResult&);
};

class DataPane final : public WorkspacePane {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    DataPane(const quesail::ConnectionProfile &, const quesail::CatalogNode &,
             quesail::QueryService &, ResolveProfile, QWidget *parent = nullptr);
    bool dirty() const { return model->pendingCount() > 0; }
    bool isLoaded() const { return loaded; }
    const quesail::CatalogNode& tableNode() const { return genericTableStructure_ && loaded ? page.schema.node : node; }
    bool isCommitting() const { return operation_ == Operation::Commit; }
    bool matchesTable(const QString &id, const quesail::CatalogNode &table,
                      bool wholeSchema = false) const;
    QString tabTitle() const;
    QJsonObject viewSettings() const;
    quesail::QueryResult cachedRows() const { return model->exportResult(); }
    quesail::ui::ExportContext exportContext() const { return exportContext_; }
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
    void cqlTableEditRequested(const quesail::CatalogNode&, quesail::CqlTableAction);
    void tablePropertiesRequested();
    void tableTaskRequested(quesail::TableAction);

private:
    enum class Operation { Idle, Load, Commit };
    quesail::QueryService &service_;
    ResolveProfile resolveProfile_;
    quesail::ui::ExportContext exportContext_;
    quesail::DatabaseKind driver_;
    quesail::CatalogNode node;
    quesail::DataPageResult page;
    quesail::DataPageRequest pending;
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
    std::optional<quesail::ConnectionProfile> autoRefreshProfile_;

    DataGridModel *model;
    quesail::ui::ObjectGrid *grid;
    QToolButton *refresh, *add, *remove, *commit, *discard, *stop, *first,
        *previous, *next, *apply;
    QComboBox *filterColumn, *filterOp, *sortColumn, *direction, *pageSize;
    QLineEdit *filterValue;
    QLabel *summary, *transaction;

    std::optional<quesail::ConnectionProfile> targetProfile();
    bool loadPage(bool automatic = false);
    void setAutoRefreshInterval(int seconds);
    void refreshAutomatically();
    QVector<int> selectedRowsForDeletion() const;
    void commitChanges();
    void finishPage(const QString &, const quesail::DataPageResult &);
    void finishCommit(const QString &, const quesail::DataCommitResult &);
    void startOperation(Operation, const QString &id, const QString &message);
    void finishOperation();
    QString applyPageResult(const quesail::DataPageResult &);
    QString applyCommitResult(const quesail::DataCommitResult &);
    void updateActions();
    void showCell();
    void editDataCriteria();
    void showColumnSortMenu(const QPoint&);
    void updateSortIndicator();
    void acceptPage(const quesail::DataPageResult&);
    void prepareFirstPage();
    QVector<quesail::DataPageRequest> history_,pendingHistory_;
    bool confirmDiscard();
    quesail::DataPageRequest controlsRequest()const;
    void queue(const quesail::DataPageRequest&,QVector<quesail::DataPageRequest>);
};
