#pragma once
#include "navidog/query_snippets.hpp"
#include "navidog/catalog.hpp"
#include <QObject>
#include <QPointer>
class NavigationPane;
class QueryPane;
class QMenu;
class QWidget;
namespace navidog { enum class NodeAction; }
QString expandStoredQuerySnippets(const QString &storePath, const QString &profileId,
                                 const QString &database, const QString &sql);
class QuerySnippetController final : public QObject {
    Q_OBJECT
public:
    QuerySnippetController(QString storePath, NavigationPane &, QWidget *owner);
    void bind(QueryPane &);
    void populate(QMenu &, navidog::NodeAction, const QString &profileId, const navidog::CatalogNode &);
    QString expand(const QString &profileId, const QString &database, const QString &sql) const;
    void open(const QString &id);
signals:
    void queryRequested(const QString &sql, const QString &profile, const QString &database);
    void errorOccurred(const QString &title, const QString &detail);
private:
    QString path_;
    NavigationPane &navigation_;
    QWidget *owner_;
    navidog::QuerySnippetLibrary library_;
    QVector<QPointer<QueryPane>> panes_;
    void reload();
    void refreshCompletions();
    void edit(const QString &profile, const QString &database, const QString &group = {},
              const QString &sql = {}, const QString &id = {});
    void group(const QString &profile, const QString &database, const QString &parent, bool rename);
    void archived(const QString &profile, const QString &database);
    void archive(const QString &id, bool value);
    void exportSql(const QString &id);
};
