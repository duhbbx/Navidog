#pragma once
#include "source_design.hpp"

namespace navidog {
QJsonObject readMysqlTriggerContext(Database &, const ConnectionProfile &, const CatalogNode &, const Cancellation &);
// Keep a recreated trigger in its original group position unless the definition
// explicitly changes its event, table, timing, or relative order.
QString mysqlTriggerRecreateSql(const QString &, const ConnectionProfile &, const QJsonObject &);
void restoreMysqlTriggerContext(Database &, const SourceDefinition &, const Cancellation &);
}
