#pragma once
#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
QStringList ysqlDumpArguments(const CatalogNode& scope,bool withData);
QString exportYugabyteSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                          const TaskContext&, bool withData);
QString exportTimescaleSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                            const TaskContext&, bool withData);
}
