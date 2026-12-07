#pragma once

#include "object_management.hpp"

namespace quesail {
enum class Db2MqtAction { Create, Edit, Refresh, Drop };

struct Db2MqtRequest {
    Db2MqtAction action = Db2MqtAction::Create;
    QString name, fullselect, comment, expectedAlterTime, expectedComment;
    bool immediate = false, populate = true, optimize = false;
};

bool supportsDb2Mqt(DatabaseKind, const CatalogNode&);
CatalogResult loadDb2Mqts(Database&, const CatalogNode&, const Cancellation&);
CatalogObjectDetails readDb2Mqt(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QStringList db2MqtStatements(const ConnectionProfile&, const CatalogNode&, const Db2MqtRequest&);
CatalogObjectChangeResult applyDb2Mqt(const ConnectionProfile&, const CatalogNode&, const Db2MqtRequest&,
                                      const Cancellation&);
}
