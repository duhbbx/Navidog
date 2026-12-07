#pragma once
#include "quesail/database_tools.hpp"
#include "quesail/metadata_cache.hpp"
#include <QRegularExpression>
namespace quesail::search_detail {
QString literal(QString, DatabaseKind);
bool isSystemDatabase(DatabaseKind, const QString&);
class TextMatcher {
public:
    explicit TextMatcher(const DatabaseSearchRequest&);
    bool matches(const QString&) const;
    SearchHighlightRanges ranges(const QString&, int from = 0) const;
    DatabaseSearchSnippet snippet(const QString&, const QString& title) const;
private:
    QPair<int, int> next(const QString&, int from) const;
    const DatabaseSearchRequest& request_;
    QRegularExpression expression_;
};
MetadataSnapshot collect(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool includeSystemObjects);
MetadataSnapshot collectIgnite(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool fields, bool indexes);
MetadataSnapshot collectKwDb(Database&, const ConnectionProfile&, const Cancellation&, bool fields, bool code, bool system);
MetadataSnapshot collectCnosDb(Database&, const ConnectionProfile&, const Cancellation&, bool fields);
MetadataSnapshot collectIoTDb(Database&, const ConnectionProfile&, const Cancellation&, bool fields);
MetadataSnapshot collectTdengine(Database&, const ConnectionProfile&, const Cancellation&, bool fields, bool code);
MetadataSnapshot collectQuestDb(Database&, const ConnectionProfile&, const Cancellation&, bool fields, bool indexes);
MetadataSnapshot collectManticore(Database&, const ConnectionProfile&, const Cancellation&, bool fields, bool indexes, bool code, bool data);
DatabaseSearchResult commands(const ConnectionProfile&, const QString&, const DatabaseSearchRequest&, const Cancellation&, const DatabaseSearchHitSink&);
DatabaseSearchResult etcdObjects(Database&, const ConnectionProfile&, const DatabaseSearchRequest&,
                                 const Cancellation&, const DatabaseSearchHitSink&);
DatabaseSearchResult zooKeeperObjects(Database&, const ConnectionProfile&, const DatabaseSearchRequest&,
                                      const Cancellation&, const DatabaseSearchHitSink&);
DatabaseSearchResult nacosObjects(Database&, const ConnectionProfile&, const QString&, const DatabaseSearchRequest&,
                                  const Cancellation&, const DatabaseSearchHitSink&);
DatabaseSearchResult consulObjects(Database&, const ConnectionProfile&, const DatabaseSearchRequest&,
                                   const Cancellation&, const DatabaseSearchHitSink&);
DatabaseSearchResult vectorObjects(const ConnectionProfile&, const QString&, const DatabaseSearchRequest&,
                                   const QString& cachePath, bool canRefresh, const Cancellation&, const DatabaseSearchHitSink&);
}
