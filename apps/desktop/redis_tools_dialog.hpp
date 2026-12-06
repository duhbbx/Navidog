#pragma once

#include "navidog/types.hpp"
#include <functional>

class QWidget;
namespace navidog { class QueryService; }

enum class RedisToolsPage { Diagnostics, DatabaseProperties, DatabaseExport };

void openRedisTools(QWidget *parent, navidog::QueryService &, const QString &profileId, const QString &title,
                    const QString &database, bool readOnly, QVector<QByteArray> keys,
                    std::function<std::optional<navidog::ConnectionProfile>()> resolve,
                    RedisToolsPage page=RedisToolsPage::Diagnostics);
