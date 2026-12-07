#pragma once
#include "namespace_design.hpp"
#include "background_tasks.hpp"
#include "table_design.hpp"
#include <QFlags>
#include <functional>

namespace quesail {
enum class DatabaseSearchScope { Data = 1, ObjectNames = 2, ObjectDefinitions = 4, Comments = 8, All = 15 };
Q_DECLARE_FLAGS(DatabaseSearchScopes, DatabaseSearchScope)
Q_DECLARE_OPERATORS_FOR_FLAGS(DatabaseSearchScopes)
enum class DatabaseSearchMode { Contains, StartsWith, Exact, WholeWord, Regex };
struct DatabaseSearchRequest {
    QString schema, text;
    DatabaseSearchScopes scope = DatabaseSearchScope::All;
    DatabaseSearchMode mode = DatabaseSearchMode::Contains;
    QStringList objectKinds;
    bool inferDocumentFields = true;
    bool excludeSystemObjects = true;
    bool separateFields = false;
    bool refreshVectorCatalog = false;
};
using SearchHighlightRanges = QVector<QPair<int, int>>;
struct DatabaseSearchSnippet {
    QString text;
    SearchHighlightRanges highlights;
};
struct DatabaseSearchHit {
    CatalogNode node;
    qint64 matches = 0;
    QString previewSql;
    QString definition;
    QString matchedIn, excerpt;
    QString objectFingerprint{};
    SearchHighlightRanges nameHighlights{};
    DatabaseSearchSnippet matchPreview{};
};
using DatabaseSearchHitSink = std::function<void(const DatabaseSearchHit&)>;
struct DatabaseSearchResult {
    QVector<DatabaseSearchHit> hits;
    QStringList warnings;
    int scanned = 0, skipped = 0, cachedScopes = 0, refreshedScopes = 0;
};
struct DatabaseProperties {
    QString charset, collation, owner;
    int userVersion = 0;
    NamespaceOptions options;
};
struct DatabaseDictionaryTable {
    QString name, comment;
    QVector<TableColumn> columns;
    QString kind, object;
    QVector<TableObject> objects;
};
struct DatabaseDictionarySection {
    int firstTable = 0;
    QString title, description;
};
struct DatabaseDictionary {
    QString scope;
    QVector<DatabaseDictionaryTable> tables;
    QVector<DatabaseDictionarySection> sections;
    QString serverVersion;
};
using DatabaseProgress = std::function<void(int, int)>;

bool supportsDatabaseEdit(DatabaseKind);
bool supportsDatabaseSqlDump(DatabaseKind, bool schema, bool withData = false);
QString exportDerbySchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportIgnite3Schema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportIgnite2Schema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportHsqlSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportTrinoSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
ConnectionProfile scopeDatabase(ConnectionProfile, const CatalogNode&);
DatabaseProperties loadDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString alterDatabaseSql(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&);
void applyDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&, const Cancellation&);
QString databaseSearchRegexError(const QString& pattern);
bool databaseSearchKindHasCode(const QString& kind);
DatabaseSearchResult searchDatabase(const ConnectionProfile&, const DatabaseSearchRequest&,
                                    const Cancellation&, const DatabaseProgress& = {});
DatabaseSearchResult searchDatabaseObjects(const ConnectionProfile&, const QString& database,
                                           const DatabaseSearchRequest&, const QString& cachePath,
                                           bool canRefresh, const Cancellation&, const DatabaseSearchHitSink& = {});
DatabaseDictionary loadDatabaseDictionary(const ConnectionProfile&, const QString& schema, const Cancellation&);
QString databaseDictionaryHtml(const DatabaseDictionary&, const Cancellation&);
}
