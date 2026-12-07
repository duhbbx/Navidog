#pragma once
#include "workspace_pane.hpp"
#include "navidog/source_design.hpp"
class SqlEditor;
class SqlEditorArea;
class QLineEdit;
class QToolButton;
class QTableView;
class QStandardItemModel;
class QLabel;
class EditorSqlTools;
class DebugPane;
class QTabWidget;
class QHBoxLayout;
class QSplitter;
class SourcePane final:public WorkspacePane {
    Q_OBJECT
public:
    navidog::ConnectionProfile profile;
    navidog::SourceDefinition baseline;
    navidog::CatalogNode node;
    QString requestId;
    bool loaded=false,loading=false,saving=false,removing=false,needsReload=false;
    SqlEditor* editor;
    DebugPane* debugger=nullptr;
    QToolButton* debug;
    void startDebugger(const navidog::ConnectionProfile&);
    bool debugging()const;
    bool canTrialTrinoDraft() const;
    QLineEdit* name;
    QToolButton *save,*reload,*stop,*copy,*run,*compile,*properties;
    QToolButton* query;
    QStandardItemModel* parameters;
    QLabel* message;
    SourcePane(const navidog::ConnectionProfile&,const navidog::CatalogNode&,bool existing,QWidget* parent=nullptr);
    bool dirty()const;
    bool sqlToolsAvailable()const;
    QString tabTitle() const;
    void setPackageSplitMode(bool, bool restored = false);
    navidog::CatalogNode desiredNode()const;
    void acceptDefinition(const navidog::SourceDefinition&);
    void recoverPackageDraft(const navidog::SourceDefinition&,bool keepEditor);
    void markPackageCreationUncertain();
    void setBusy(bool) override;
    void setSqlTools(const EditorSqlTools &tools) { sqlTools_ = &tools; }
    void openSqlTool(EditorSqlTool) override;
    QJsonObject sessionState()const override;
    void restoreState(const QJsonObject&);
signals:
    void saveRequested();
    void reloadRequested();
    void compileRequested();
    void propertiesRequested();
    void stopRequested();
    void callRequested();
    void queryRequested();
    void debugRequested();
    void mysqlTestCopyRequested();
    void debugQueryRequested(const QString&);
    void traceCallRequested();
    void draftChanged();
    void formatRequested();
    void packageSplitRequested();
    void materializedViewRevisionRequested();
private:
    SqlEditorArea *editorArea_;
    QTabWidget* sections_;
    QHBoxLayout *toolbar_, *splitToolbar_;
    QWidget *splitToolRow_;
    QLabel *connectionContext_;
    QToolButton *format_, *convert_, *outlineToggle_, *splitButton_ = nullptr;
    QToolButton* materializedViewRevision_ = nullptr;
    QToolButton* deploymentDefinition_ = nullptr;
    bool outlineBeforeSplit_ = false;
    bool serviceBusy_=false, parameterMetadataLoaded_=false;
    const EditorSqlTools *sqlTools_ = nullptr;
};

class PackageSplitPane final : public WorkspacePane {
public:
    PackageSplitPane(SourcePane *spec, SourcePane *body, bool restored = false);
    SourcePane *const spec;
    SourcePane *const body;
    QToolButton *const detachButton;
    SourcePane *activeEditor() const { return active_; }
    void selectEditor(SourcePane *);
    QString tabTitle() const;
    bool dirty() const;
    void clearDeletedBody();
    void setBusy(bool) override;
    void openSqlTool(EditorSqlTool) override;
    QJsonObject sessionState() const override;
    void restoreLayout(const QJsonObject &);
private:
    QSplitter *splitter_;
    SourcePane *active_;
};

QVector<SourcePane *> sourceEditors(QWidget *);
SourcePane *activeSourceEditor(QWidget *);
WorkspacePane *sourceWorkspace(SourcePane *);
