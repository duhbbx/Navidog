#pragma once

#include "catalog.hpp"

namespace navidog {
enum class InnoDbTransportAction { Discard, Import };
struct InnoDbTransportState {
    QString tableId, spaceId, file, error, unavailable;
    bool discarded = false;
};
struct InnoDbTransportResult {
    QString error;
    bool applied = false, submitted = false, cancelled = false;
};
bool supportsInnoDbTablespaceTransport(DatabaseKind, const CatalogNode&);
InnoDbTransportState readInnoDbTransportState(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString innoDbTransportSql(const ConnectionProfile&, const CatalogNode&, InnoDbTransportAction);
InnoDbTransportResult applyInnoDbTransport(const ConnectionProfile&, const CatalogNode&, InnoDbTransportAction,
                                          const InnoDbTransportState&, const Cancellation&);
}
