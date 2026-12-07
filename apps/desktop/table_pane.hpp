#pragma once
#include "workspace_pane.hpp"
#include "table_object_model.hpp"
#include <QMap>
#include <QTabWidget>
#include <QAbstractTableModel>
#include <functional>
class QTableView;
class QLineEdit;
class QPlainTextEdit;
namespace quesail::ui { class ContextSelect; }
class SqlReadOnlyView;
class SqlEditor;
class QLabel;
class QToolButton;
class QCheckBox;
class QSpinBox;
class QFrame;
class TableColumnModel final : public QAbstractTableModel {
    Q_OBJECT
    quesail::DatabaseKind driver_;
public:
    QVector<quesail::TableColumn> columns;
    explicit TableColumnModel(quesail::DatabaseKind driver,QObject* parent=nullptr)
        :QAbstractTableModel(parent),driver_(driver){}
    int rowCount(const QModelIndex& parent={})const override {return parent.isValid()?0:columns.size();}
    int columnCount(const QModelIndex& parent={})const override {return parent.isValid()?0:13;}
    QVariant data(const QModelIndex&,int role)const override;
    QVariant headerData(int,Qt::Orientation,int role)const override;
    Qt::ItemFlags flags(const QModelIndex&)const override;
    bool setData(const QModelIndex&,const QVariant&,int role)override;
    void resetColumns(QVector<quesail::TableColumn>);
    void addColumn(quesail::DatabaseKind);
    void removeColumn(int);
    void insertColumn(int,quesail::DatabaseKind);
    void moveColumn(int,int);
    int adjacentPrimaryKey(int row, int offset) const;
    void movePrimaryKey(int row, int offset);
};
class TablePane final : public WorkspacePane {
    Q_OBJECT
public:
    TableColumnModel* model;
    QTableView* fields;
    QLineEdit* name;
    SqlReadOnlyView* sql;
    QLabel* message;
    QToolButton *save,*reload,*add,*remove,*stop;
    QTabWidget* sections;
    QMap<int,TableObjectModel*> objectModels;
    QMap<int,QTableView*> objectViews;
    SqlEditor *triggerSql = nullptr;
    QPlainTextEdit *comment;
    QMap<QString,QLineEdit*> options;
    QCheckBox *withoutRowid,*strict;
    QToolButton *insert,*up,*down;
    void focusObject(const QString& kind,const QString& name={},int operation=0);
    using ReferenceChoices = std::function<void(const QStringList&, const QString&)>;
    using ReferenceLoader = std::function<void(QObject*, const quesail::CatalogNode&, ReferenceChoices)>;
    void setReferenceLoader(ReferenceLoader loader) { referenceLoader_ = std::move(loader); }
    void setSchemaChoices(const QStringList &);
    void focusName();
    void commitEditor();
    explicit TablePane(const quesail::ConnectionProfile&,const quesail::CatalogNode&,bool existing,QWidget* parent=nullptr);
    quesail::TableDefinition definition()const;
    const quesail::TableDefinition &originalDefinition() const { return baseline; }
    const quesail::CatalogNode &tableNode() const { return baseline.node; }
    bool matchesTable(const QString &id, const quesail::CatalogNode &, bool wholeSchema = false) const;
    bool isLoaded() const { return loaded; }
    bool designInProgress() const { return designInProgress_; }
    bool canSave() const;
    bool dirty()const;
    QString tabTitle() const;
    void setBusy(bool) override;
    void updateWorkspaceActivity(Activity) override;
    void requestReload();
    void requestSave();
    void setConnectionProfile(const quesail::ConnectionProfile &);
    void setDesignInProgress(bool, const QString &status = {});
    void invalidateTable(const QString &replacementName = {});
    void invalidateConnection();
    void acceptDefinition(const quesail::TableDefinition&);
    QString applyDesignResult(const quesail::TableDesignResult &, bool saved);
    QJsonObject sessionState()const override;
    void restoreState(const QJsonObject&);
private:
    enum class Feedback { Info, Warning, Error };
    void updateDraftTriggerContext(const quesail::TableDefinition&);
    QString draftTriggerTarget_;
    QFrame* feedbackBar_;
    QLabel* feedbackIcon_;
    void setFeedback(const QString&, Feedback = Feedback::Info);
    quesail::ConnectionProfile profile;
    quesail::TableDefinition baseline;
    quesail::ui::ContextSelect *createSchema_ = nullptr, *tablespacePicker_ = nullptr;
    quesail::ui::ContextSelect *placementMode_ = nullptr, *placementKey_ = nullptr;
    quesail::ui::ContextSelect *snowflakeTableType_ = nullptr;
    QCheckBox *databricksCatalogCommits_ = nullptr, *storageWriteMode_ = nullptr;
    quesail::ui::ContextSelect *storageProvider_ = nullptr;
    QSpinBox *inceptorBuckets_ = nullptr;
    QLineEdit *goldenDbGroups_ = nullptr, *timescaleInterval_ = nullptr;
    quesail::ui::ContextSelect *timescaleTimeColumn_ = nullptr;
    ReferenceLoader referenceLoader_;
    bool designInProgress_ = false, workspaceBusy_ = false, exclusiveOperation_ = false;
    bool loaded = false, needsReload = false;
    QString pendingKind, pendingName;
    int pendingOperation = 0;
    void updateSql();
    QWidget* fieldPage_;
    void addItem(bool insertAtCurrent=false);
    void removeItem();
    void updateTools();
    void syncTriggerEditor();
signals:
    void saveRequested();
    void reloadRequested();
    void stopRequested();
    void draftChanged();
};
