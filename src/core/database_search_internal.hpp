#pragma once
#include "navidog/database_tools.hpp"
#include "navidog/metadata_cache.hpp"
namespace navidog::search_detail {
QString literal(QString, DatabaseKind);
MetadataSnapshot collect(Database&, const ConnectionProfile&, const QString&, const Cancellation&);
DatabaseSearchResult commands(const ConnectionProfile&, const QString&, const DatabaseSearchRequest&, const Cancellation&);
}
