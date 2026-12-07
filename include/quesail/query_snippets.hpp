#pragma once
#include "local_store.hpp"
#include <QVector>
#include <functional>

namespace quesail {
struct QuerySnippetGroup {
    QString id, profileId, database, parentId, name;
};
struct QuerySnippet {
    QString id, profileId, database, groupId, name, description, sql;
    bool archived = false;
};
struct QueryFileGroup {
    QString profileId, database, schema, fileName, groupId;
};
struct QuerySnippetLibrary {
    QVector<QuerySnippetGroup> groups;
    QVector<QuerySnippet> snippets;
    QVector<QueryFileGroup> files;
    int groupDepth(const QString &id) const;
    QString groupPath(const QString &id) const;
    const QuerySnippet *find(const QString &id) const;
    void validate() const;
};
QString queryLibraryDirectory(const QString &workspace, const QString &profileId,
                              const QString &database, const QString &schema);
QuerySnippetLibrary loadQuerySnippets(const QString &storePath);
// Read/modify/write under BEGIN IMMEDIATE; failures leave the library intact.
void updateQuerySnippets(const QString &storePath, const std::function<void(QuerySnippetLibrary &)> &);
// References are recognized only outside SQL strings, quoted identifiers and comments.
// Archived snippets remain resolvable. References are scoped to connection/database.
using SavedQueryResolver = std::function<QString(const QString &)>;
QString expandQuerySnippets(const QuerySnippetLibrary &, const QString &profileId,
                           const QString &database, const QString &sql,
                           const SavedQueryResolver &queries = {});
}
