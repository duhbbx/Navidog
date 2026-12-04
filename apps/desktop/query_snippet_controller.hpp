#pragma once
#include "navidog/query_snippets.hpp"
#include "workspace_pane.hpp"
#include "navidog/catalog.hpp"
#include <QObject>
#include <QPointer>
class NavigationPane;
class EditorSqlTools;
class QueryPane;
class SqlEditor;
class SqlEditorArea;
class QBoxLayout;
class QLabel;
namespace navidog::ui { class TextInput; class ContextSelect; }
class QMenu;
class QWidget;
namespace navidog { enum class NodeAction; }
QString expandStoredQuerySnippets(const QString &storePath, const QString &profileId,
                                 const QString &database, const QString &sql);
class QuerySnippetPane final : public WorkspacePane {
    Q_OBJECT
public:
    QuerySnippetPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft,
                     const navidog::QuerySnippetLibrary &library, bool outlineOpen);
    QJsonObject sessionState() const override;
    QString tabTitle() const;
    bool dirty() const;
    SqlEditor *sqlEditor() const { return editor_; }
    void setSqlTools(const EditorSqlTools &);
    void openSqlTool(EditorSqlTool) override;
    const navidog::QuerySnippet &baseline() const { return baseline_; }
    navidog::QuerySnippet draft() const;
    void updateGroups(const navidog::QuerySnippetLibrary &);
    void selectGroup(const QString &);
    void showSaveError(const QString &);
    void markSaved(navidog::QuerySnippet);
    void focusEditor();
signals:
    void changed();
    void saveRequested();
    void newGroupRequested();
    void formatRequested();
protected:
    void resizeEvent(QResizeEvent *) override;
private:
    navidog::QuerySnippet baseline_;
    navidog::ui::TextInput *name_, *description_;
    navidog::ui::ContextSelect *groups_;
    SqlEditor *editor_;
    SqlEditorArea *editorArea_;
    const EditorSqlTools *sqlTools_ = nullptr;
    QBoxLayout *metadata_;
    QLabel *feedback_;
};

class QuerySnippetController final : public QObject {
    Q_OBJECT
public:
    QuerySnippetController(QString storePath, NavigationPane &, QWidget *owner);
    void bind(QueryPane &);
    void populate(QMenu &, navidog::NodeAction, const QString &profileId, const navidog::CatalogNode &);
    QString expand(const QString &profileId, const QString &database, const QString &sql) const;
    void open(const QString &id);
    void restorePane(const QJsonObject &);
    const navidog::QuerySnippetLibrary &library() const { return library_; }
    void edit(const QString &profile, const QString &database, const QString &group = {},
              const QString &sql = {}, const QString &id = {});
    QString createGroup(const QString &profile, const QString &database, const QString &parent);
    void renameGroup(const QString &id);
    void removeGroup(const QString &id);
    void archived(const QString &profile, const QString &database);
    void archive(const QString &id, bool value);
    void reload();
signals:
    void libraryChanged();
    void paneRequested(QuerySnippetPane *pane);
    void queryRequested(const QString &sql, const QString &profile, const QString &database);
    void errorOccurred(const QString &title, const QString &detail);
private:
    QString path_;
    NavigationPane &navigation_;
    QWidget *owner_;
    navidog::QuerySnippetLibrary library_;
    QVector<QPointer<QueryPane>> panes_;
    void refreshCompletions();
    void updateCompletions(const WorkspacePane &, SqlEditor &);
    void bindEditor(WorkspacePane &, SqlEditor &);
    void openPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft, bool outlineOpen = true);
    void save(QuerySnippetPane &);
    void exportSql(const QString &id);
};
